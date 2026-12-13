/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Benchmark/GraphFormatterBenchmark.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Benchmark/ElkLayoutAdapter.h"
#include "BlueprintAutoLayout.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/Blueprint.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "Layout/SlateRect.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"
#include "Templates/ValueOrError.h"
#include "Tests/UndoTestUtils.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace GraphFormatter::Benchmark::Tests
{
namespace CompareTestsPrivate
{
constexpr const TCHAR* RepresentativeBlueprintPath =
	TEXT("/Game/Player/HeldObject/BPC_ResourceCarrier.BPC_ResourceCarrier");
constexpr const TCHAR* RepresentativeGraphName = TEXT("DropHeldActor");
constexpr double FixtureNodeWidth = 160.0;
constexpr double FixtureNodeWidthStep = 48.0;
constexpr double FixtureNodeHeight = 96.0;
constexpr double FixturePinTop = 32.0;
constexpr double FixturePinPitch = 20.0;

constexpr int32 CommentShift = 64;
constexpr int32 CommentGrowth = 96;
const FIntPoint CommentOrigin(-32, -64);
const FIntPoint CommentSize(480, 240);
const FIntPoint FirstKnotPosition(0, 0);
const FIntPoint SecondKnotPosition(320, 0);
const FIntPoint FirstBranchPosition(0, 320);
const FIntPoint SecondBranchPosition(480, 320);

struct FTransientBlueprint
{
	TStrongObjectPtr<UBlueprint> Blueprint;
	UEdGraph* Graph = nullptr;
};

template<typename ValueType>
[[nodiscard]]
FString CompareErrorText(const TValueOrError<ValueType, FString>& Result)
{ return Result.HasError() ? Result.GetError() : FString(); }

[[nodiscard]]
UEdGraph* AddCompareTestGraph(UObject& Outer, const FName Name)
{
	UEdGraph* Graph = NewObject<UEdGraph>(&Outer, Name, RF_Transient | RF_Transactional);
	Graph->Schema = UEdGraphSchema_K2::StaticClass();
	return Graph;
}

[[nodiscard]]
FTransientBlueprint MakeCompareTestBlueprint(const TCHAR* Purpose)
{
	const FString PackageName = FString::Printf(
		TEXT("/Temp/GraphFormatterCompareTests/%s_%s"), Purpose, *FGuid::NewGuid().ToString(EGuidFormats::Digits)
	);
	UPackage* Package = CreatePackage(*PackageName);
	Package->SetFlags(RF_Transient);
	FTransientBlueprint Fixture;
	Fixture.Blueprint.Reset(NewObject<UBlueprint>(Package, TEXT("BP_CompareFixture"), RF_Transient | RF_Transactional));
	Fixture.Graph = AddCompareTestGraph(*Fixture.Blueprint, TEXT("Main"));
	Fixture.Blueprint->FunctionGraphs.Add(Fixture.Graph);
	return Fixture;
}

[[nodiscard]]
FTransientBlueprint CopyCompareTestBlueprint(const FTransientBlueprint& Source)
{
	FTransientBlueprint Copy;
	Copy.Blueprint.Reset(K2::DuplicateBlueprintKeepingName(*Source.Blueprint, TEXT("CompareTest")));
	const bool bHasGraph = Copy.Blueprint.IsValid() && !Copy.Blueprint->FunctionGraphs.IsEmpty();
	Copy.Graph = bHasGraph ? Copy.Blueprint->FunctionGraphs[0].Get() : nullptr;
	return Copy;
}

UK2Node_Knot* AddCompareTestKnot(UEdGraph& Graph, const FIntPoint Position)
{
	FGraphNodeCreator<UK2Node_Knot> Creator(Graph);
	UK2Node_Knot* Knot = Creator.CreateNode(false);
	Knot->NodePosX = Position.X;
	Knot->NodePosY = Position.Y;
	Creator.Finalize();
	return Knot;
}

UK2Node_IfThenElse* AddCompareTestBranch(UEdGraph& Graph, const FIntPoint Position)
{
	FGraphNodeCreator<UK2Node_IfThenElse> Creator(Graph);
	UK2Node_IfThenElse* Branch = Creator.CreateNode(false);
	Branch->NodePosX = Position.X;
	Branch->NodePosY = Position.Y;
	Creator.Finalize();
	return Branch;
}

[[nodiscard]]
TValueOrError<void, FString> ValidateCompareTestWithoutAnchor(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const UEdGraphPin* Pin
)
{
	K2::FGraphGeometrySnapshot Missing = Geometry;
	Missing.Pins.Remove(Pin);
	--Missing.RequestedVisiblePinCount;
	--Missing.CapturedPinCount;
	return FGraphFormatterBenchmark::ValidateGeometryForComparison(Graph, Missing);
}

UEdGraphNode_Comment* AddCompareTestComment(UEdGraph& Graph, const FIntPoint Position, const FIntPoint Size)
{
	FGraphNodeCreator<UEdGraphNode_Comment> Creator(Graph);
	UEdGraphNode_Comment* Comment = Creator.CreateNode(false);
	Creator.Finalize();
	Comment->NodePosX = Position.X;
	Comment->NodePosY = Position.Y;
	Comment->NodeWidth = Size.X;
	Comment->NodeHeight = Size.Y;
	return Comment;
}

[[nodiscard]]
UEdGraphNode* FindCompareTestNode(const UEdGraph& Graph, const FGuid& NodeGuid)
{
	const TObjectPtr<UEdGraphNode>* Match =
		Graph.Nodes.FindByPredicate([&NodeGuid](const TObjectPtr<UEdGraphNode>& Node)
									{ return Node != nullptr && Node->NodeGuid == NodeGuid; });
	return Match != nullptr ? Match->Get() : nullptr;
}

[[nodiscard]]
UEdGraphPin* FindCompareTestPin(const UEdGraphNode& Node, const EEdGraphPinDirection Direction)
{
	UEdGraphPin* const* Match = Node.Pins.FindByPredicate([Direction](const UEdGraphPin* Pin)
														  { return Pin != nullptr && Pin->Direction == Direction; });
	return Match != nullptr ? *Match : nullptr;
}

[[nodiscard]]
UEdGraph* FindCompareTestGraph(UBlueprint& Blueprint, const FName GraphName)
{
	TArray<UEdGraph*> Graphs;
	Blueprint.GetAllGraphs(Graphs);
	UEdGraph** Match = Graphs.FindByPredicate([GraphName](const UEdGraph* Graph)
											  { return Graph != nullptr && Graph->GetFName() == GraphName; });
	return Match != nullptr ? *Match : nullptr;
}

[[nodiscard]]
FVector2D CompareTestNodeSize(const UEdGraphNode& Node, const int32 NodeIndex)
{
	const double PinHeight = FixturePinTop + FixturePinPitch * static_cast<double>(Node.Pins.Num());
	const double Width = Node.NodeWidth > 0 ? static_cast<double>(Node.NodeWidth)
											: FixtureNodeWidth + FixtureNodeWidthStep * static_cast<double>(NodeIndex);
	const double Height = Node.NodeHeight > 0 ? static_cast<double>(Node.NodeHeight)
											  : FMath::Max(FixtureNodeHeight, PinHeight);
	return FVector2D(Width, Height);
}

void AddCompareTestPins(K2::FGraphGeometrySnapshot& Geometry, const UEdGraphNode& Node, const FVector2D Position, const FVector2D Size)
{
	int32 InputOrdinal = 0;
	int32 OutputOrdinal = 0;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr) { continue; }
		const int32 Ordinal = Pin->Direction == EGPD_Input ? InputOrdinal++ : OutputOrdinal++;
		const FVector2D Offset(Pin->Direction == EGPD_Input ? 0.0 : Size.X, FixturePinTop + FixturePinPitch * Ordinal);
		K2::FGraphPinGeometrySnapshot PinGeometry;
		PinGeometry.PinId = Pin->PinId;
		PinGeometry.NodeGuid = Node.NodeGuid;
		PinGeometry.NodeOffset = Offset;
		PinGeometry.Anchor = Position + Offset;
		Geometry.Pins.Add(Pin, MoveTemp(PinGeometry));
		++Geometry.RequestedVisiblePinCount;
		++Geometry.CapturedPinCount;
	}
}

void AddCompareTestNodeGeometry(K2::FGraphGeometrySnapshot& Geometry, const UEdGraphNode& Node)
{
	const FVector2D Position(Node.NodePosX, Node.NodePosY);
	const FVector2D Size = CompareTestNodeSize(Node, Geometry.Nodes.Num());
	K2::FGraphNodeGeometrySnapshot NodeGeometry;
	NodeGeometry.NodeGuid = Node.NodeGuid;
	NodeGeometry.PersistedPosition = Position;
	NodeGeometry.Position = Position;
	NodeGeometry.Bounds = FSlateRect::FromPointAndExtent(Position, Size);
	NodeGeometry.PositionSource = K2::EGraphNodePositionSource::SlateGeometry;
	NodeGeometry.SizeSource = K2::EGraphNodeSizeSource::SlateGeometry;
	Geometry.Nodes.Add(&Node, MoveTemp(NodeGeometry));
	++Geometry.RequestedNodeCount;
	++Geometry.CapturedNodeBoundsCount;
	AddCompareTestPins(Geometry, Node, Position, Size);
}

[[nodiscard]]
K2::FGraphGeometrySnapshot MakeCompareTestGeometry(const UEdGraph& Graph)
{
	K2::FGraphGeometrySnapshot Geometry;
	Geometry.Status = K2::EGraphGeometrySnapshotStatus::Ready;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		if (const UEdGraphNode* Node = Pointer.Get()) { AddCompareTestNodeGeometry(Geometry, *Node); }
	}
	return Geometry;
}

[[nodiscard]]
TOptional<double> BoundsWidth(const K2::FGraphGeometrySnapshot& Geometry, const UEdGraphNode* Node)
{
	const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(Node);
	if (NodeGeometry == nullptr || !NodeGeometry->HasBounds()) { return {}; }
	const FSlateRect& Bounds = NodeGeometry->Bounds.GetValue();
	return Bounds.Right - Bounds.Left;
}

enum class EWidthAgreement : uint8
{
	Same,
	Different,
};

[[nodiscard]]
EWidthAgreement CompareWidths(const TOptional<double> Actual, const TOptional<double> Expected)
{
	const bool bSame = Actual.IsSet() && Expected.IsSet() && FMath::IsNearlyEqual(*Actual, *Expected);
	return bSame ? EWidthAgreement::Same : EWidthAgreement::Different;
}

struct FRemapCase
{
	const K2::FGraphGeometrySnapshot& Source;
	const K2::FGraphGeometrySnapshot& Remapped;
	const UEdGraphNode& SourceNode;
	const UEdGraphNode& TargetNode;
};

enum class EAnchorAgreement : uint8
{
	Same,
	Different,
	Missing,
};

[[nodiscard]]
EAnchorAgreement CompareRemappedAnchor(const FRemapCase& Case, const EEdGraphPinDirection Direction)
{
	const UEdGraphPin* SourcePin = FindCompareTestPin(Case.SourceNode, Direction);
	const UEdGraphPin* TargetPin = FindCompareTestPin(Case.TargetNode, Direction);
	const K2::FGraphPinGeometrySnapshot* Expected = SourcePin != nullptr ? Case.Source.FindPin(SourcePin) : nullptr;
	const K2::FGraphPinGeometrySnapshot* Actual = TargetPin != nullptr ? Case.Remapped.FindPin(TargetPin) : nullptr;
	if (Expected == nullptr || Actual == nullptr) { return EAnchorAgreement::Missing; }
	return Actual->NodeOffset.Equals(Expected->NodeOffset) ? EAnchorAgreement::Same : EAnchorAgreement::Different;
}

enum class EDiagnosticPresence : uint8
{
	Present,
	Absent,
};

[[nodiscard]]
EDiagnosticPresence FindGeometryDiagnostic(
	const K2::FGraphGeometrySnapshot& Geometry, const K2::EGraphGeometryDiagnosticCode Code, const FGuid& NodeGuid
)
{
	const bool bFound =
		Geometry.Diagnostics.ContainsByPredicate([Code, &NodeGuid](const K2::FGraphGeometryDiagnostic& Diagnostic)
												 { return Diagnostic.Code == Code && Diagnostic.NodeGuid == NodeGuid; });
	return bFound ? EDiagnosticPresence::Present : EDiagnosticPresence::Absent;
}

struct FUndoHistoryState
{
	int32 QueueLength = 0;
	int32 UndoCount = 0;
	FGuid RedoTransactionId;
};

[[nodiscard]]
FUndoHistoryState CaptureUndoHistory(UTransactor& Transactor)
{
	FUndoHistoryState State;
	State.QueueLength = Transactor.GetQueueLength();
	State.UndoCount = Transactor.GetUndoCount();
	State.RedoTransactionId = Transactor.GetRedoContext().TransactionId;
	return State;
}

void TestUndoHistoryUnchanged(FAutomationTestBase& Test, const FUndoHistoryState& Before, const FUndoHistoryState& After)
{
	Test.TestEqual(TEXT("keeps the editor undo queue length"), After.QueueLength, Before.QueueLength);
	Test.TestEqual(TEXT("keeps the editor undo position"), After.UndoCount, Before.UndoCount);
	Test.TestTrue(TEXT("keeps the editor redo entry"), After.RedoTransactionId == Before.RedoTransactionId);
}

enum class ERedoProbe : uint8
{
	Ready,
	Unavailable,
};

// WHY: FixSubObjectReferencesPostUndoRedo dereferences the GeneratedClass of any Blueprint outer, so the probe has none.
[[nodiscard]]
TStrongObjectPtr<UEdGraph> MakeUndoProbe()
{
	const FString PackageName = FString::Printf(
		TEXT("/Temp/GraphFormatterCompareTests/UndoProbe_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
	);
	UPackage* Package = CreatePackage(*PackageName);
	Package->SetFlags(RF_Transient);
	return TStrongObjectPtr<UEdGraph>(NewObject<UEdGraph>(Package, NAME_None, RF_Transient | RF_Transactional));
}

void EditUndoProbe(UEdGraph& Probe, const TCHAR* Title)
{
	const FScopedTransaction Transaction(FText::FromString(Title));
	Probe.Modify();
	Probe.GraphGuid = FGuid::NewGuid();
}

[[nodiscard]]
ERedoProbe PrepareRedoEntry(UEdGraph& Probe)
{
	const TOptional<FGuid> NewestBefore = K2::Tests::NewestUndoableTransactionId();
	EditUndoProbe(Probe, TEXT("GraphFormatter Compare redo probe"));
	const TOptional<FGuid> EditId = K2::Tests::TransactionAddedSince(NewestBefore);
	// WHY: without its own entry, Undo would revert an unrelated editor edit; the ID match also refuses an expired entry.
	if (K2::Tests::UndoIfNewest(EditId, true) != K2::Tests::EUndoResult::Undone) { return ERedoProbe::Unavailable; }
	return GEditor->Trans->CanRedo() ? ERedoProbe::Ready : ERedoProbe::Unavailable;
}

struct FLayoutFixture
{
	FTransientBlueprint Source;
	FGuid CommentGuid;
	FGuid FirstKnotGuid;
	FGuid SecondKnotGuid;
};

[[nodiscard]]
FLayoutFixture MakeLayoutFixture()
{
	FLayoutFixture Fixture{ MakeCompareTestBlueprint(TEXT("LayoutChange")) };
	UEdGraph& Graph = *Fixture.Source.Graph;
	const UEdGraphNode_Comment* Comment = AddCompareTestComment(Graph, CommentOrigin, CommentSize);
	const UK2Node_Knot* First = AddCompareTestKnot(Graph, FirstKnotPosition);
	const UK2Node_Knot* Second = AddCompareTestKnot(Graph, SecondKnotPosition);
	First->GetOutputPin()->MakeLinkTo(Second->GetInputPin());
	Fixture.CommentGuid = Comment->NodeGuid;
	Fixture.FirstKnotGuid = First->NodeGuid;
	Fixture.SecondKnotGuid = Second->NodeGuid;
	return Fixture;
}

[[nodiscard]]
int32 CountKnots(const UEdGraph& Graph)
{
	int32 Count = 0;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		Count += Node != nullptr && Node->IsA<UK2Node_Knot>() ? 1 : 0;
	}
	return Count;
}

#if PLATFORM_WINDOWS
constexpr double HangingProcessTimeoutSeconds = 1.0;
constexpr double MaximumTimeoutReturnSeconds = 10.0;
constexpr double ProcessExitGraceSeconds = 5.0;
constexpr float ProcessPollSeconds = 0.05f;

enum class EProcessPresence : uint8
{
	Gone,
	StillRunning,
};

[[nodiscard]]
EProcessPresence WaitForProcessExit(const uint32 ProcessId)
{
	const double Deadline = FPlatformTime::Seconds() + ProcessExitGraceSeconds;
	while (FPlatformProcess::IsApplicationRunning(ProcessId))
	{
		if (FPlatformTime::Seconds() >= Deadline) { return EProcessPresence::StillRunning; }
		FPlatformProcess::Sleep(ProcessPollSeconds);
	}
	return EProcessPresence::Gone;
}

[[nodiscard]]
FString CommandShell()
{
	const FString ComSpec = FPlatformMisc::GetEnvironmentVariable(TEXT("ComSpec"));
	return ComSpec.IsEmpty() ? FString(TEXT("cmd.exe")) : ComSpec;
}
#endif
} // namespace CompareTestsPrivate

#if PLATFORM_WINDOWS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareElkTimeoutTest,
	"Project.Unit Tests.GraphFormatter.Compare.ElkProcessTimesOutAndIsKilled",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareElkTimeoutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	FBoundedProcessRequest Request;
	Request.Executable = CommandShell();
	Request.Arguments = TEXT("/c ping -n 30 127.0.0.1");
	Request.TimeoutSeconds = HangingProcessTimeoutSeconds;
	const double Start = FPlatformTime::Seconds();
	const FBoundedProcessResult Result = RunBoundedProcess(Request);
	const double Elapsed = FPlatformTime::Seconds() - Start;
	TestEqual(
		TEXT("a process that outlives its limit is reported as timed out"), Result.Status, EBoundedProcessStatus::TimedOut
	);
	TestTrue(
		*FString::Printf(TEXT("the runner returns soon after the limit (%.1f s)"), Elapsed), Elapsed < MaximumTimeoutReturnSeconds
	);
	if (!TestTrue(TEXT("the runner reports the launched process id"), Result.ProcessId != 0)) { return false; }
	TestEqual(TEXT("the timed-out process is gone"), WaitForProcessExit(Result.ProcessId), EProcessPresence::Gone);
	return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareUndoIsolationTest,
	"Project.Unit Tests.GraphFormatter.Compare.UndoIsolationRestoresEditorHistory",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareUndoIsolationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	if (!TestTrue(TEXT("the editor has an undo buffer"), GEditor != nullptr && GEditor->Trans != nullptr))
	{
		return false;
	}
	const UTransactor* OriginalBuffer = GEditor->Trans.Get();
	const TStrongObjectPtr<UEdGraph> Probe = MakeUndoProbe();
	const TStrongObjectPtr<UEdGraph> Edited = MakeUndoProbe();
	if (!TestEqual(TEXT("prepares an editor redo entry"), PrepareRedoEntry(*Probe), ERedoProbe::Ready))
	{
		return false;
	}
	const FUndoHistoryState Before = CaptureUndoHistory(*GEditor->Trans);
	{
		const K2::FScopedIsolatedUndoBuffer Isolation;
		TestEqual(TEXT("isolates the editor undo buffer"), Isolation.GetIsolation(), K2::EUndoIsolation::Isolated);
		EditUndoProbe(*Edited, TEXT("GraphFormatter isolated edit"));
	}
	TestTrue(TEXT("restores the editor undo buffer object"), GEditor->Trans.Get() == OriginalBuffer);
	TestUndoHistoryUnchanged(*this, Before, CaptureUndoHistory(*GEditor->Trans));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareUndoHistoryTest,
	"Project.Unit Tests.GraphFormatter.Compare.RunLeavesEditorUndoHistoryUnchanged",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareUndoHistoryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	if (!TestTrue(TEXT("the editor has an undo buffer"), GEditor != nullptr && GEditor->Trans != nullptr))
	{
		return false;
	}
	UBlueprint* SourceBlueprint = LoadObject<UBlueprint>(nullptr, RepresentativeBlueprintPath);
	if (!TestNotNull(TEXT("loads the representative Blueprint"), SourceBlueprint)) { return false; }
	UEdGraph* SourceGraph = FindCompareTestGraph(*SourceBlueprint, RepresentativeGraphName);
	if (!TestNotNull(TEXT("finds the representative graph"), SourceGraph)) { return false; }
	const TStrongObjectPtr<UEdGraph> Probe = MakeUndoProbe();
	if (!TestEqual(TEXT("prepares an editor redo entry"), PrepareRedoEntry(*Probe), ERedoProbe::Ready))
	{
		return false;
	}
	const UTransactor* OriginalBuffer = GEditor->Trans.Get();
	const FUndoHistoryState Before = CaptureUndoHistory(*GEditor->Trans);
	const FBenchmarkRunOrError Created =
		FGraphFormatterBenchmark::CreateHeadlessRun(*SourceBlueprint, *SourceGraph, MakeCompareTestGeometry(*SourceGraph));
	TestTrue(*FString::Printf(TEXT("creates the comparison run: %s"), *CompareErrorText(Created)), Created.HasValue());
	TestTrue(TEXT("keeps the editor undo buffer object"), GEditor->Trans.Get() == OriginalBuffer);
	TestUndoHistoryUnchanged(*this, Before, CaptureUndoHistory(*GEditor->Trans));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareUnchangedCopyTest,
	"Project.Unit Tests.GraphFormatter.Compare.UnchangedCopyIsNotALayoutChange",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareUnchangedCopyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FLayoutFixture Fixture = MakeLayoutFixture();
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Fixture.Source);
	if (!TestNotNull(TEXT("copies the fixture graph"), Copy.Graph)) { return false; }
	TestEqual(
		TEXT("an untouched copy is not a layout change"),
		DetectLayoutChange(*Fixture.Source.Graph, *Copy.Graph),
		ELayoutChange::Unchanged
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareCommentChangeTest,
	"Project.Unit Tests.GraphFormatter.Compare.CommentOnlyChangeIsALayoutChange",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareCommentChangeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FLayoutFixture Fixture = MakeLayoutFixture();
	const FTransientBlueprint Moved = CopyCompareTestBlueprint(Fixture.Source);
	const FTransientBlueprint Resized = CopyCompareTestBlueprint(Fixture.Source);
	UEdGraphNode* MovedComment = Moved.Graph != nullptr ? FindCompareTestNode(*Moved.Graph, Fixture.CommentGuid) : nullptr;
	UEdGraphNode* ResizedComment = Resized.Graph != nullptr ? FindCompareTestNode(*Resized.Graph, Fixture.CommentGuid)
															: nullptr;
	if (!TestNotNull(TEXT("finds the moved comment"), MovedComment)
		|| !TestNotNull(TEXT("finds the resized comment"), ResizedComment))
	{
		return false;
	}
	MovedComment->NodePosX += CommentShift;
	ResizedComment->NodeWidth += CommentGrowth;
	TestEqual(
		TEXT("a moved comment is a layout change"), DetectLayoutChange(*Fixture.Source.Graph, *Moved.Graph), ELayoutChange::Changed
	);
	TestEqual(
		TEXT("a resized comment is a layout change"),
		DetectLayoutChange(*Fixture.Source.Graph, *Resized.Graph),
		ELayoutChange::Changed
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareKnotReplacementTest,
	"Project.Unit Tests.GraphFormatter.Compare.KnotReplacementIsALayoutChange",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareKnotReplacementTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FLayoutFixture Fixture = MakeLayoutFixture();
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Fixture.Source);
	UK2Node_Knot* First =
		Copy.Graph != nullptr ? Cast<UK2Node_Knot>(FindCompareTestNode(*Copy.Graph, Fixture.FirstKnotGuid)) : nullptr;
	UEdGraphNode* Second = Copy.Graph != nullptr ? FindCompareTestNode(*Copy.Graph, Fixture.SecondKnotGuid) : nullptr;
	if (!TestNotNull(TEXT("finds the first copied knot"), First)
		|| !TestNotNull(TEXT("finds the second copied knot"), Second))
	{
		return false;
	}
	const FIntPoint SecondPosition(Second->NodePosX, Second->NodePosY);
	(void)Copy.Graph->RemoveNode(Second);
	const UK2Node_Knot* Replacement = AddCompareTestKnot(*Copy.Graph, SecondPosition);
	First->GetOutputPin()->MakeLinkTo(Replacement->GetInputPin());
	TestEqual(TEXT("the replacement keeps the knot count"), CountKnots(*Copy.Graph), CountKnots(*Fixture.Source.Graph));
	TestEqual(
		TEXT("a replaced knot is a layout change"), DetectLayoutChange(*Fixture.Source.Graph, *Copy.Graph), ELayoutChange::Changed
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareDetachedCaptureTest,
	"Project.Unit Tests.GraphFormatter.Compare.DetachedCaptureReportsMissingBounds",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareDetachedCaptureTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Fixture = MakeCompareTestBlueprint(TEXT("DetachedCapture"));
	(void)AddCompareTestKnot(*Fixture.Graph, FirstKnotPosition);
	const UEdGraphNode_Comment* Comment = AddCompareTestComment(*Fixture.Graph, CommentOrigin, FIntPoint::ZeroValue);
	const K2::FGraphGeometrySnapshot Geometry = K2::FGraphGeometrySnapshot::CaptureDetached(*Fixture.Graph);
	const K2::FGraphNodeGeometrySnapshot* CommentGeometry = Geometry.FindNode(Comment);
	TestTrue(TEXT("the zero-size comment has no bounds"), CommentGeometry == nullptr || !CommentGeometry->HasBounds());
	TestEqual(
		TEXT("a capture with a node missing bounds is incomplete"), Geometry.GetCoverage(), K2::EGraphGeometryCoverage::Incomplete
	);
	TestEqual(
		TEXT("the capture names the node without bounds"),
		FindGeometryDiagnostic(Geometry, K2::EGraphGeometryDiagnosticCode::NodeGeometryUnavailable, Comment->NodeGuid),
		EDiagnosticPresence::Present
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareRemapCountsTest,
	"Project.Unit Tests.GraphFormatter.Compare.RemapCountsOnlyMatchedEntries",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareRemapCountsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Source = MakeCompareTestBlueprint(TEXT("RemapCounts"));
	(void)AddCompareTestKnot(*Source.Graph, FirstKnotPosition);
	const UK2Node_Knot* Second = AddCompareTestKnot(*Source.Graph, SecondKnotPosition);
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Source);
	if (!TestNotNull(TEXT("copies the fixture graph"), Copy.Graph)) { return false; }
	const K2::FGraphGeometrySnapshot Geometry = MakeCompareTestGeometry(*Source.Graph);

	const K2::FGraphGeometrySnapshot Full = Geometry.RemapToGraph(*Source.Graph, *Copy.Graph);
	TestEqual(TEXT("an exact copy remaps every node"), Full.Nodes.Num(), Source.Graph->Nodes.Num());
	TestEqual(TEXT("an exact copy has complete coverage"), Full.GetCoverage(), K2::EGraphGeometryCoverage::Complete);

	UEdGraphNode* SecondCopy = FindCompareTestNode(*Copy.Graph, Second->NodeGuid);
	if (!TestNotNull(TEXT("finds the copied second knot"), SecondCopy)) { return false; }
	(void)Copy.Graph->RemoveNode(SecondCopy);
	const K2::FGraphGeometrySnapshot Partial = Geometry.RemapToGraph(*Source.Graph, *Copy.Graph);
	TestEqual(TEXT("counts only node bounds that matched"), Partial.CapturedNodeBoundsCount, Partial.Nodes.Num());
	TestEqual(TEXT("counts only pin anchors that matched"), Partial.CapturedPinCount, Partial.Pins.Num());
	TestEqual(TEXT("a remap that lost a node is incomplete"), Partial.GetCoverage(), K2::EGraphGeometryCoverage::Incomplete);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareRemapNodeGuidTest,
	"Project.Unit Tests.GraphFormatter.Compare.RemapRejectsDuplicateNodeGuids",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareRemapNodeGuidTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Source = MakeCompareTestBlueprint(TEXT("RemapNodeGuids"));
	const UK2Node_Knot* First = AddCompareTestKnot(*Source.Graph, FirstKnotPosition);
	const UK2Node_Knot* Second = AddCompareTestKnot(*Source.Graph, SecondKnotPosition);
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Source);
	UEdGraphNode* FirstCopy = Copy.Graph != nullptr ? FindCompareTestNode(*Copy.Graph, First->NodeGuid) : nullptr;
	UEdGraphNode* SecondCopy = Copy.Graph != nullptr ? FindCompareTestNode(*Copy.Graph, Second->NodeGuid) : nullptr;
	if (!TestNotNull(TEXT("finds the first copy"), FirstCopy) || !TestNotNull(TEXT("finds the second copy"), SecondCopy))
	{
		return false;
	}
	SecondCopy->NodeGuid = FirstCopy->NodeGuid;
	const K2::FGraphGeometrySnapshot Geometry = MakeCompareTestGeometry(*Source.Graph);
	const K2::FGraphGeometrySnapshot Remapped = Geometry.RemapToGraph(*Source.Graph, *Copy.Graph);
	TestEqual(
		TEXT("the first copy keeps the first node's size"),
		CompareWidths(BoundsWidth(Remapped, FirstCopy), BoundsWidth(Geometry, First)),
		EWidthAgreement::Same
	);
	TestEqual(
		TEXT("the second copy keeps the second node's size"),
		CompareWidths(BoundsWidth(Remapped, SecondCopy), BoundsWidth(Geometry, Second)),
		EWidthAgreement::Same
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareRemapPinIdTest,
	"Project.Unit Tests.GraphFormatter.Compare.RemapRejectsAmbiguousPinIds",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareRemapPinIdTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Source = MakeCompareTestBlueprint(TEXT("RemapPinIds"));
	UK2Node_Knot* Duplicate = AddCompareTestKnot(*Source.Graph, FirstKnotPosition);
	UK2Node_Knot* Invalid = AddCompareTestKnot(*Source.Graph, SecondKnotPosition);
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Source);
	UK2Node_Knot* DuplicateCopy =
		Copy.Graph != nullptr ? Cast<UK2Node_Knot>(FindCompareTestNode(*Copy.Graph, Duplicate->NodeGuid)) : nullptr;
	UK2Node_Knot* InvalidCopy =
		Copy.Graph != nullptr ? Cast<UK2Node_Knot>(FindCompareTestNode(*Copy.Graph, Invalid->NodeGuid)) : nullptr;
	if (!TestNotNull(TEXT("finds the duplicate-id copy"), DuplicateCopy)
		|| !TestNotNull(TEXT("finds the invalid-id copy"), InvalidCopy))
	{
		return false;
	}
	DuplicateCopy->GetInputPin()->PinId = DuplicateCopy->GetOutputPin()->PinId;
	for (UEdGraphPin* Pin :
		 { Invalid->GetInputPin(), Invalid->GetOutputPin(), InvalidCopy->GetInputPin(), InvalidCopy->GetOutputPin() })
	{
		Pin->PinId.Invalidate();
	}
	const K2::FGraphGeometrySnapshot Geometry = MakeCompareTestGeometry(*Source.Graph);
	const K2::FGraphGeometrySnapshot Remapped = Geometry.RemapToGraph(*Source.Graph, *Copy.Graph);
	const FRemapCase DuplicateCase{ Geometry, Remapped, *Duplicate, *DuplicateCopy };
	const FRemapCase InvalidCase{ Geometry, Remapped, *Invalid, *InvalidCopy };
	TestEqual(
		TEXT("a duplicated pin id keeps the output anchor on the output pin"),
		CompareRemappedAnchor(DuplicateCase, EGPD_Output),
		EAnchorAgreement::Same
	);
	TestEqual(
		TEXT("a duplicated pin id keeps the input anchor on the input pin"),
		CompareRemappedAnchor(DuplicateCase, EGPD_Input),
		EAnchorAgreement::Same
	);
	TestEqual(
		TEXT("an invalid pin id keeps the output anchor on the output pin"),
		CompareRemappedAnchor(InvalidCase, EGPD_Output),
		EAnchorAgreement::Same
	);
	TestEqual(
		TEXT("an invalid pin id keeps the input anchor on the input pin"),
		CompareRemappedAnchor(InvalidCase, EGPD_Input),
		EAnchorAgreement::Same
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareRemapOrdinalTest,
	"Project.Unit Tests.GraphFormatter.Compare.RemapChecksPinOrdinalFallback",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareRemapOrdinalTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Source = MakeCompareTestBlueprint(TEXT("RemapOrdinal"));
	const UK2Node_Knot* Knot = AddCompareTestKnot(*Source.Graph, FirstKnotPosition);
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Source);
	UEdGraphNode* KnotCopy = Copy.Graph != nullptr ? FindCompareTestNode(*Copy.Graph, Knot->NodeGuid) : nullptr;
	if (!TestNotNull(TEXT("finds the copied knot"), KnotCopy)) { return false; }
	KnotCopy->Pins.Swap(0, 1);
	for (UEdGraphPin* Pin : KnotCopy->Pins)
	{
		Pin->PinId = FGuid::NewGuid();
	}
	const K2::FGraphGeometrySnapshot Geometry = MakeCompareTestGeometry(*Source.Graph);
	const K2::FGraphGeometrySnapshot Remapped = Geometry.RemapToGraph(*Source.Graph, *Copy.Graph);
	const FRemapCase Case{ Geometry, Remapped, *Knot, *KnotCopy };
	TestNotEqual(
		TEXT("the output pin never takes the input anchor"), CompareRemappedAnchor(Case, EGPD_Output), EAnchorAgreement::Different
	);
	TestNotEqual(
		TEXT("the input pin never takes the output anchor"), CompareRemappedAnchor(Case, EGPD_Input), EAnchorAgreement::Different
	);
	TestEqual(TEXT("counts only pin anchors that matched"), Remapped.CapturedPinCount, Remapped.Pins.Num());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareLinkedAnchorTest,
	"Project.Unit Tests.GraphFormatter.Compare.RequiresAnchorForEveryLinkedPin",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareLinkedAnchorTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Fixture = MakeCompareTestBlueprint(TEXT("LinkedAnchors"));
	const UK2Node_IfThenElse* First = AddCompareTestBranch(*Fixture.Graph, FirstBranchPosition);
	const UK2Node_IfThenElse* Second = AddCompareTestBranch(*Fixture.Graph, SecondBranchPosition);
	First->GetThenPin()->MakeLinkTo(Second->GetExecPin());
	const UK2Node_Knot* FirstKnot = AddCompareTestKnot(*Fixture.Graph, FirstKnotPosition);
	const UK2Node_Knot* SecondKnot = AddCompareTestKnot(*Fixture.Graph, SecondKnotPosition);
	FirstKnot->GetOutputPin()->MakeLinkTo(SecondKnot->GetInputPin());
	const K2::FGraphGeometrySnapshot Geometry = MakeCompareTestGeometry(*Fixture.Graph);
	const TValueOrError<void, FString> Complete =
		FGraphFormatterBenchmark::ValidateGeometryForComparison(*Fixture.Graph, Geometry);
	TestTrue(*FString::Printf(TEXT("complete anchors are accepted: %s"), *CompareErrorText(Complete)), Complete.HasValue());

	const TValueOrError<void, FString> Rejected =
		ValidateCompareTestWithoutAnchor(*Fixture.Graph, Geometry, Second->GetExecPin());
	TestTrue(TEXT("a linked pin without an anchor is rejected"), Rejected.HasError());
	TestTrue(
		TEXT("the rejection is reported as geometry that is not ready"),
		CompareErrorText(Rejected).StartsWith(TEXT("Benchmark geometry is not ready"))
	);
	const TValueOrError<void, FString> KnotCentre =
		ValidateCompareTestWithoutAnchor(*Fixture.Graph, Geometry, SecondKnot->GetInputPin());
	TestTrue(
		*FString::Printf(TEXT("a knot pin uses the knot centre: %s"), *CompareErrorText(KnotCentre)), KnotCentre.HasValue()
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareNestedGraphLookupTest,
	"Project.Unit Tests.GraphFormatter.Compare.CopiedGraphLookupUsesNestedPath",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareNestedGraphLookupTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using namespace CompareTestsPrivate;
	const FTransientBlueprint Source = MakeCompareTestBlueprint(TEXT("NestedGraphs"));
	UEdGraph* ParentA = AddCompareTestGraph(*Source.Blueprint, TEXT("ParentA"));
	UEdGraph* ParentB = AddCompareTestGraph(*Source.Blueprint, TEXT("ParentB"));
	Source.Blueprint->FunctionGraphs.Add(ParentA);
	Source.Blueprint->FunctionGraphs.Add(ParentB);
	UEdGraph* NestedA = AddCompareTestGraph(*ParentA, TEXT("Nested"));
	UEdGraph* NestedB = AddCompareTestGraph(*ParentB, TEXT("Nested"));
	ParentA->SubGraphs.Add(NestedA);
	ParentB->SubGraphs.Add(NestedB);
	NestedB->GraphGuid = NestedA->GraphGuid;
	const FTransientBlueprint Copy = CopyCompareTestBlueprint(Source);
	if (!TestTrue(TEXT("copies the fixture Blueprint"), Copy.Blueprint.IsValid())) { return false; }

	const TValueOrError<UEdGraph*, FString> Found = K2::FindCopiedGraph(*Copy.Blueprint, *Source.Blueprint, *NestedB);
	if (!TestTrue(*FString::Printf(TEXT("finds a copied graph: %s"), *CompareErrorText(Found)), Found.HasValue()))
	{
		return false;
	}
	TestEqual(
		TEXT("finds the copy at the same nested path"),
		Found.GetValue()->GetPathName(Copy.Blueprint.Get()),
		NestedB->GetPathName(Source.Blueprint.Get())
	);

	const FTransientBlueprint Foreign = MakeCompareTestBlueprint(TEXT("ForeignGraph"));
	UEdGraph* ForeignNested = AddCompareTestGraph(*Foreign.Graph, TEXT("Nested"));
	Foreign.Graph->SubGraphs.Add(ForeignNested);
	const TValueOrError<UEdGraph*, FString> Rejected =
		K2::FindCopiedGraph(*Copy.Blueprint, *Source.Blueprint, *ForeignNested);
	TestTrue(TEXT("a graph from another Blueprint is not matched by its short name"), Rejected.HasError());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormatterCompareBpalPinOrderTest,
	"Project.Unit Tests.GraphFormatter.Compare.BlueprintAutoLayoutPinOrderIsStrictWeak",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormatterCompareBpalPinOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FName Names[] = { TEXT("Then"), TEXT("execute"), TEXT("Completed"), TEXT("Else") };
	for (const FName& A : Names)
	{
		TestFalse(
			*FString::Printf(TEXT("%s does not precede itself"), *A.ToString()), BlueprintAutoLayoutExecPinPrecedes(A, A)
		);
		for (const FName& B : Names)
		{
			const bool bBothWays = BlueprintAutoLayoutExecPinPrecedes(A, B) && BlueprintAutoLayoutExecPinPrecedes(B, A);
			TestFalse(*FString::Printf(TEXT("%s and %s are not ordered both ways"), *A.ToString(), *B.ToString()), bBothWays);
			for (const FName& C : Names)
			{
				const bool bChain = BlueprintAutoLayoutExecPinPrecedes(A, B) && BlueprintAutoLayoutExecPinPrecedes(B, C);
				const bool bTransitive = !bChain || BlueprintAutoLayoutExecPinPrecedes(A, C);
				TestTrue(
					*FString::Printf(TEXT("%s, %s, %s order transitively"), *A.ToString(), *B.ToString(), *C.ToString()),
					bTransitive
				);
			}
		}
	}
	return true;
}
} // namespace GraphFormatter::Benchmark::Tests

#endif
