/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "FormatterSettings.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2ExecutionSpine.h"
#include "K2/K2InputWire.h"
#include "K2/K2ReadabilityScore.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2/K2RerouteRouter.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Algo/AnyOf.h"
#include "Scorecard/GraphFormatterScorecard.h"
#include "K2Node.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/AutomationTest.h"
#include "UObject/UObjectGlobals.h"

namespace GraphFormatter::K2::Tests
{
namespace
{
constexpr double GeometryEpsilon = 1.0;
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr double LayoutCellSize = 128.0;

struct FBlueprintCorpusEntry
{
	const TCHAR* Label;
	const TCHAR* ObjectPath;
	const TCHAR* SelectionEvidence;
	const TCHAR* RequiredFormattedGraph = nullptr;
};

// This is deliberately a checked-in manifest, not a test-discovery query. Local editor history and
// currently opened Perforce files select candidates, then a fresh .T3D review admits them here. That
// keeps CI deterministic while retaining the authored graphs that matter most to day-to-day work.
const FBlueprintCorpusEntry BlueprintCorpus[] = {
	{
     TEXT("LoomLift.LargeEventAndFunctionGraphs"),
     TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomLift.BP_LoomLift"),
     TEXT("most recently opened large Loom Blueprint; currently edited"),
	 },
	{
     TEXT("LoomLiftCatWalk.CurrentLargeTopLevelBlueprint"),
     TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomLiftCatWalk.BP_LoomLiftCatWalk"),
     TEXT("recently saved large Loom lift/catwalk Blueprint; EventGraph is a required formatting repro"),
     TEXT("EventGraph"),
	 },
	{
     TEXT("LoomModuleItem.RecentCoreItem"),
     TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomModuleItem.BP_LoomModuleItem"),
     TEXT("recently opened and most recently saved Loom item Blueprint"),
	 },
	{
     TEXT("LoomDroneClamp.MostFrequentlyOpenedModule"),
     TEXT("/Game/Development/LoomCradle/Blueprints/Modules/BP_LoomMod_DroneClamp.BP_LoomMod_DroneClamp"),
     TEXT("highest local Blueprint-open count in the current editing sessions"),
	 },
	{
     TEXT("LoomLightCable.RecentModule"),
     TEXT("/Game/Development/LoomCradle/Blueprints/Modules/BP_LoomMod_LightCable.BP_LoomMod_LightCable"),
     TEXT("recently opened and saved module Blueprint"),
	 },
	{
     TEXT("LoomCradleHex.CurrentFormattingRepro"),
     TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomCradleHex.BP_LoomCradleHex"),
     TEXT("current simple-function grid-alignment and inherited-graph formatting repro"),
	 },
	{
     TEXT("DrinkMeStation.HighRevisionLargeGraph"),
     TEXT("/Game/Blueprints/DrinkMe/BP_DrinkMeStation.BP_DrinkMeStation"),
     TEXT("highest-revision currently edited Blueprint and large hand-formatted graph"),
	 },
	{
     TEXT("DrinkMeIngredientSlot.RecentlyOpened"),
     TEXT("/Game/Blueprints/DrinkMe/BP_DrinkMeIngredientSlot.BP_DrinkMeIngredientSlot"),
     TEXT("recently opened DrinkMe slot Blueprint"),
	 },
	{
     TEXT("DrinkMeOutputSlot.FrequentlyEditedSibling"),
     TEXT("/Game/Blueprints/DrinkMe/BP_DrinkMeOutputSlot.BP_DrinkMeOutputSlot"),
     TEXT("frequently revised sibling of the recent DrinkMe slot graph"),
	 },
	{
     TEXT("WorldItemSlot.RecentLargeGraph"),
     TEXT("/Game/Blueprints/Items/BP_WorldItemSlot.BP_WorldItemSlot"),
     TEXT("recently opened large item-slot Blueprint"),
	 },
	{
     TEXT("WorldItem.FrequentlyEditedFoundation"),
     TEXT("/Game/Blueprints/Items/BP_WorldItem.BP_WorldItem"),
     TEXT("frequently revised foundational item Blueprint"),
	 },
	{
     TEXT("ResourceCarrier.CurrentFormattingRepro"),
     TEXT("/Game/Player/HeldObject/BPC_ResourceCarrier.BPC_ResourceCarrier"),
     TEXT("current DropHeldActor no-op and DetachActor spacing/reroute-column repros"),
     TEXT("DropHeldActor"),
	 },
};

struct FEdgeSample
{
	const UEdGraphNode* Source = nullptr;
	const UEdGraphNode* Target = nullptr;
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	TArray<FVector2D> RenderedPoints;
	bool bExecution = false;
	bool bPreferredExecution = false;
};

struct FResolvedLogicalPath
{
	const UEdGraphPin* Target = nullptr;
	TArray<FVector2D> Waypoints;
};

struct FGraphQualityMetrics
{
	int32 NodeCount = 0;
	int32 NodeOverlapCount = 0;
	/** Semantic pairs, or a reroute whose drawn centre is inside the other node. */
	int32 VisibleOverlapCount = 0;
	int32 BackwardExecutionEdgeCount = 0;
	int32 BackwardDataEdgeCount = 0;
	int32 NonStraightPreferredExecutionEdgeCount = 0;
	/** Includes data-over-exec pairs; ExecutionOnlyCrossingCount is the exec-over-exec part. */
	int32 ExecutionCrossingCount = 0;
	int32 ExecutionOnlyCrossingCount = 0;
	int32 DataCrossingCount = 0;
	int32 WireThroughNodeCount = 0;
	int32 InsufficientHorizontalNodeGapCount = 0;
	int32 InsufficientStraightExecutionGapCount = 0;
	double BackwardDataDistance = 0.0;
	double PreferredExecutionVerticalError = 0.0;
	TArray<FString> ExecutionCrossings;
	TArray<FString> DataCrossings;
	TArray<FString> WiresThroughNodes;
	TArray<FString> InsufficientHorizontalNodeGaps;
	TArray<FString> InsufficientStraightExecutionGaps;
	TMap<const UEdGraphNode*, FVector2D> Positions;
	TArray<const UEdGraphNode*> ExecutionRoots;
};

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

[[nodiscard]]
FString NodeIdentity(const UEdGraphNode& Node)
{
	return Node.NodeGuid.IsValid() ? Node.NodeGuid.ToString(EGuidFormats::Digits)
								   : FString::Printf(TEXT("%s:%s"), *Node.GetClass()->GetPathName(), *Node.GetName());
}

[[nodiscard]]
int32 FindPinIndex(const UEdGraphNode& Node, const UEdGraphPin& Pin)
{
	for (int32 Index = 0; Index < Node.Pins.Num(); ++Index)
	{
		if (Node.Pins[Index] == &Pin) { return Index; }
	}
	return INDEX_NONE;
}

[[nodiscard]]
FString PinIdentity(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const int32 PinIndex = Node != nullptr ? FindPinIndex(*Node, Pin) : INDEX_NONE;
	const FString PinGuid = Pin.PersistentGuid.IsValid()
							  ? Pin.PersistentGuid.ToString(EGuidFormats::Digits)
							  : (Pin.PinId.IsValid() ? Pin.PinId.ToString(EGuidFormats::Digits) : TEXT("NoGuid"));
	return FString::Printf(
		TEXT("%s:%s:%d:%s:%d"),
		Node != nullptr ? *NodeIdentity(*Node) : TEXT("NoNode"),
		*PinGuid,
		PinIndex,
		*Pin.PinName.ToString(),
		static_cast<int32>(Pin.Direction.GetValue())
	);
}

[[nodiscard]]
TArray<FString> CaptureTopology(const UEdGraph& Graph)
{
	TArray<FString> Links;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (LinkedPin != nullptr) { Links.Add(PinIdentity(*Pin) + TEXT("->") + PinIdentity(*LinkedPin)); }
			}
		}
	}
	Links.Sort();
	return Links;
}

void ResolveLogicalTargets(
	const UEdGraphPin& CandidateInput, TSet<const UEdGraphPin*>& VisitedPins, TArray<const UEdGraphPin*>& OutTargets
)
{
	if (VisitedPins.Contains(&CandidateInput)) { return; }
	VisitedPins.Add(&CandidateInput);
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(CandidateInput.GetOwningNodeUnchecked());
	if (Knot == nullptr || !FK2RerouteRouter::IsGeneratedRerouteNode(Knot) || &CandidateInput != Knot->GetInputPin())
	{
		OutTargets.Add(&CandidateInput);
		return;
	}

	const UEdGraphPin* KnotOutput = Knot->GetOutputPin();
	if (KnotOutput == nullptr) { return; }
	for (const UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
	{
		if (LinkedPin != nullptr) { ResolveLogicalTargets(*LinkedPin, VisitedPins, OutTargets); }
	}
}

[[nodiscard]]
TArray<FString> CaptureLogicalTopology(const UEdGraph& Graph)
{
	TArray<FString> Links;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || FK2RerouteRouter::IsGeneratedRerouteNode(Node)) { continue; }
		for (const UEdGraphPin* OutputPin : Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
			{
				if (LinkedPin == nullptr) { continue; }
				TSet<const UEdGraphPin*> VisitedPins;
				TArray<const UEdGraphPin*> Targets;
				ResolveLogicalTargets(*LinkedPin, VisitedPins, Targets);
				for (const UEdGraphPin* Target : Targets)
				{
					Links.Add(PinIdentity(*OutputPin) + TEXT("->") + PinIdentity(*Target));
				}
			}
		}
	}
	Links.Sort();
	return Links;
}

[[nodiscard]]
int32 CountAuthoredNodes(const UEdGraph& Graph)
{
	int32 Count = 0;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		if (NodePointer != nullptr && !FK2RerouteRouter::IsGeneratedRerouteNode(NodePointer.Get())) { ++Count; }
	}
	return Count;
}

[[nodiscard]]
FString CaptureGraphState(const UEdGraph& Graph)
{
	TArray<FString> NodeStates;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		NodeStates.Add(
			FString::Printf(
				TEXT("%s|%s|%d|%d|%d|%d"),
				*NodeIdentity(*Node),
				*Node->GetClass()->GetPathName(),
				Node->NodePosX,
				Node->NodePosY,
				Node->NodeWidth,
				Node->NodeHeight
			)
		);
	}
	NodeStates.Sort();
	const TArray<FString> Topology = CaptureTopology(Graph);
	return FString::Join(NodeStates, TEXT("\n")) + TEXT("\n--links--\n") + FString::Join(Topology, TEXT("\n"));
}

TAutoConsoleVariable<FString> CVarCorpusDumpDirectory(
	TEXT("GraphFormatter.Corpus.DumpDirectory"),
	TEXT(""),
	TEXT("Measurement only: write each corpus graph's before, after and second-press states in the scorecard format.")
);

/** One corpus graph's states for `scorecard.py render`; inert unless the dump directory is set. */
class FCorpusDump
{
public:
	FCorpusDump(const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, FString InFileName)
		: Sizes(&Geometry)
		, FileName(MoveTemp(InFileName))
	{
		if (CVarCorpusDumpDirectory.GetValueOnGameThread().IsEmpty()) { return; }
		Record = MakeShared<FJsonObject>();
		Record->SetNumberField(TEXT("schema"), 1);
		Record->SetNumberField(TEXT("cell"), 128);
		Record->SetStringField(TEXT("graph"), FileName);
		Record->SetObjectField(TEXT("before"), Scorecard::ExportGraphState(Graph, Sizes));
	}

	void Add(const TCHAR* State, const TCHAR* ResultField, const UEdGraph& Graph, const FK2FormatResult& Result)
	{
		if (!Record.IsValid()) { return; }
		Record->SetObjectField(State, Scorecard::ExportGraphState(Graph, Sizes));
		Record->SetObjectField(ResultField, Scorecard::ExportFormatResult(Result));
	}

	~FCorpusDump()
	{
		if (!Record.IsValid()) { return; }
		const FString Directory = CVarCorpusDumpDirectory.GetValueOnGameThread();
		Scorecard::WriteGraphRecord(Record.ToSharedRef(), FPaths::Combine(Directory, FileName + TEXT(".json")));
	}

private:
	TSharedPtr<FJsonObject> Record;
	const FGraphGeometrySnapshot* Sizes;
	FString FileName;
};

/** The 1:1 node sizes and pin offsets of the graph under test; null measures with fallback sizes. */
const FGraphGeometrySnapshot* GOracleGeometry = nullptr;

struct FScopedOracleGeometry
{
	explicit FScopedOracleGeometry(const FGraphGeometrySnapshot& Geometry)
		: Previous(GOracleGeometry)
	{ GOracleGeometry = &Geometry; }
	~FScopedOracleGeometry() { GOracleGeometry = Previous; }
	FScopedOracleGeometry(const FScopedOracleGeometry&) = delete;
	FScopedOracleGeometry& operator=(const FScopedOracleGeometry&) = delete;
	const FGraphGeometrySnapshot* Previous;
};

/**
 * Detached-widget sizes are what the editor draws at 1:1; NodeWidth/NodeHeight are zero for most K2
 * nodes, and the 160x80 fallback was wrong for 89% of real nodes. Captured from current positions.
 */
[[nodiscard]]
FGraphGeometrySnapshot MeasureCorpusGeometry(const UEdGraph& Graph)
{
	FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(Graph);
	Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
	return Geometry;
}

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node)
{
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(RerouteKnotWidth, RerouteKnotHeight); }
	if (const FGraphNodeGeometrySnapshot* Measured = GOracleGeometry != nullptr ? GOracleGeometry->FindNode(&Node) : nullptr;
		Measured != nullptr && Measured->Bounds.IsSet())
	{
		const FSlateRect& Bounds = Measured->Bounds.GetValue();
		return FVector2D(Bounds.Right - Bounds.Left, Bounds.Bottom - Bounds.Top);
	}
	return FVector2D(
		Node.NodeWidth >= 1 ? static_cast<double>(Node.NodeWidth) : FallbackNodeWidth,
		Node.NodeHeight >= 1 ? static_cast<double>(Node.NodeHeight) : FallbackNodeHeight
	);
}

[[nodiscard]]
const UEdGraphNode* FindNodeByObjectName(const UEdGraph& Graph, const TCHAR* Name)
{
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && Node->GetName() == Name) { return Node; }
	}
	return nullptr;
}

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin);

/**
 * A reroute either aligns to its pin column or the formatter reports that aligning it would create a
 * hard defect (a wire under a node, or an overlap) and kept its authored column. With true node sizes
 * two DetachActor reroutes are in the second case; 160x80 fallback sizes hid that conflict.
 */
[[nodiscard]]
bool KeptColumnForHardDefect(const FK2FormatResult& Result, const TCHAR* Knot)
{
	const FString Move = FString::Printf(TEXT("moving '%s' to"), Knot);
	for (const FString& Diagnostic : Result.Diagnostics)
	{
		const int32 Start = Diagnostic.Find(Move);
		if (!Diagnostic.StartsWith(TEXT("Kept ")) || Start == INDEX_NONE) { continue; }
		const int32 Next =
			Diagnostic.Find(TEXT("; moving '"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Start + 1);
		const FString Reason = Next == INDEX_NONE ? Diagnostic.Mid(Start) : Diagnostic.Mid(Start, Next - Start);
		if (Reason.Contains(TEXT("makes a wire pass through a new node"))
			|| Reason.Contains(TEXT("creates a new node overlap")))
		{
			return true;
		}
	}
	return false;
}

void VerifyResourceCarrierDetachRerouteColumns(
	FAutomationTestBase& Test, const FString& Context, const UEdGraph& Graph, const FK2FormatResult& Result
)
{
	struct FExpectedAlignment
	{
		const TCHAR* Knot;
		const TCHAR* SemanticNode;
		bool bInputColumn = false;
	};
	const FExpectedAlignment ExpectedAlignments[] = {
		{ TEXT("K2Node_Knot_2"), TEXT("K2Node_CallFunction_43"), true },
		{ TEXT("K2Node_Knot_0"), TEXT("K2Node_CallFunction_43") },
		{ TEXT("K2Node_Knot_1"), TEXT("K2Node_CallFunction_0") },
		{ TEXT("K2Node_Knot_3"), TEXT("K2Node_Message_1") },
		{ TEXT("K2Node_Knot_4"), TEXT("K2Node_VariableSet_0") },
		{ TEXT("K2Node_Knot_5"), TEXT("K2Node_IfThenElse_0") },
		{ TEXT("K2Node_Knot_6"), TEXT("K2Node_CallFunction_1"), true },
	};
	for (const FExpectedAlignment& Expected : ExpectedAlignments)
	{
		const UEdGraphNode* Knot = FindNodeByObjectName(Graph, Expected.Knot);
		const UEdGraphNode* SemanticNode = FindNodeByObjectName(Graph, Expected.SemanticNode);
		Test.TestNotNull(*FString::Printf(TEXT("%s: finds reroute '%s'"), *Context, Expected.Knot), Knot);
		Test.TestNotNull(
			*FString::Printf(TEXT("%s: finds semantic column node '%s'"), *Context, Expected.SemanticNode), SemanticNode
		);
		if (Knot == nullptr || SemanticNode == nullptr) { continue; }
		const double KnotCenterX = static_cast<double>(Knot->NodePosX) + RerouteKnotWidth * 0.5;
		// The column is a real pin anchor, which sits inside the node edge: the pin wired to this
		// reroute, else (bus continuation) the node's output column, its rightmost output anchor.
		double ExpectedPinX = static_cast<double>(SemanticNode->NodePosX)
							+ (Expected.bInputColumn ? 0.0 : ResolveNodeSize(*SemanticNode).X);
		const EEdGraphPinDirection SemanticDirection = Expected.bInputColumn ? EGPD_Input : EGPD_Output;
		TOptional<double> WiredPinX;
		TOptional<double> OutputColumnX;
		for (const UEdGraphPin* Pin : SemanticNode->Pins)
		{
			if (Pin == nullptr || Pin->Direction != SemanticDirection) { continue; }
			const double PinX = ResolvePinAnchor(*Pin).X;
			OutputColumnX = OutputColumnX.IsSet() ? FMath::Max(OutputColumnX.GetValue(), PinX) : PinX;
			if (!WiredPinX.IsSet()
				&& Pin->LinkedTo.ContainsByPredicate(
					[Knot](const UEdGraphPin* Linked)
					{ return Linked != nullptr && Linked->GetOwningNodeUnchecked() == Knot; }
				))
			{
				WiredPinX = PinX;
			}
		}
		if (WiredPinX.IsSet()) { ExpectedPinX = WiredPinX.GetValue(); }
		else if (!Expected.bInputColumn && OutputColumnX.IsSet()) { ExpectedPinX = OutputColumnX.GetValue(); }
		if (!FMath::IsNearlyEqual(KnotCenterX, ExpectedPinX, GeometryEpsilon)
			&& KeptColumnForHardDefect(Result, Expected.Knot))
		{
			Test.AddInfo(
				FString::Printf(
					TEXT("%s: reroute '%s' kept its authored column because aligning it would create a hard defect"),
					*Context,
					Expected.Knot
				)
			);
			continue;
		}
		Test.TestTrue(
			*FString::Printf(
				TEXT("%s: reroute '%s' center %.0f aligns with the %s pin column %.0f of '%s'"),
				*Context,
				Expected.Knot,
				KnotCenterX,
				Expected.bInputColumn ? TEXT("input") : TEXT("output"),
				ExpectedPinX,
				Expected.SemanticNode
			),
			FMath::IsNearlyEqual(KnotCenterX, ExpectedPinX, GeometryEpsilon)
		);
	}
}

[[nodiscard]]
int32 DirectionOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return 0; }
	int32 Ordinal = 0;
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Ordinal; }
	}
	return Ordinal;
}

[[nodiscard]]
bool IsPreferredExecutionPin(const UEdGraphPin& Pin)
{ return K2::IsSpineExecutionPin(Pin); }

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return FVector2D::ZeroVector; }
	const FVector2D Position(Node->NodePosX, Node->NodePosY);
	const FVector2D Size = ResolveNodeSize(*Node);
	if (Node->IsA<UK2Node_Knot>()) { return Position + Size * 0.5; }
	if (const FGraphPinGeometrySnapshot* Measured = GOracleGeometry != nullptr ? GOracleGeometry->FindPin(&Pin) : nullptr)
	{
		return Position + Measured->NodeOffset;
	}

	const double MaximumY = FMath::Max(FallbackPinTop, Size.Y - FallbackPinPitch * 0.5);
	const double Y = FMath::Clamp(
		FallbackPinTop + static_cast<double>(DirectionOrdinal(Pin)) * FallbackPinPitch, FallbackPinTop, MaximumY
	);
	return Position + FVector2D(Pin.Direction == EGPD_Input ? 0.0 : Size.X, Y);
}

void ResolveLogicalPaths(
	const UEdGraphPin& CandidateInput,
	TSet<const UEdGraphPin*>& Traversal,
	TArray<FVector2D>& Waypoints,
	TArray<FResolvedLogicalPath>& OutPaths
)
{
	if (Traversal.Contains(&CandidateInput)) { return; }
	Traversal.Add(&CandidateInput);
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(CandidateInput.GetOwningNodeUnchecked());
	if (Knot == nullptr || !FK2RerouteRouter::IsGeneratedRerouteNode(Knot) || &CandidateInput != Knot->GetInputPin())
	{
		FResolvedLogicalPath& Path = OutPaths.AddDefaulted_GetRef();
		Path.Target = &CandidateInput;
		Path.Waypoints = Waypoints;
		Traversal.Remove(&CandidateInput);
		return;
	}

	Waypoints.Add(ResolvePinAnchor(CandidateInput));
	if (const UEdGraphPin* KnotOutput = Knot->GetOutputPin())
	{
		for (const UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
		{
			if (LinkedPin != nullptr) { ResolveLogicalPaths(*LinkedPin, Traversal, Waypoints, OutPaths); }
		}
	}
	Waypoints.Pop(EAllowShrinking::No);
	Traversal.Remove(&CandidateInput);
}

[[nodiscard]]
bool TryAverageConnectedPinAnchor(const UEdGraphPin& Pin, FVector2D& OutAverage)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* LinkedPin : Pin.LinkedTo)
	{
		if (LinkedPin == nullptr) { continue; }
		Sum += ResolvePinAnchor(*LinkedPin);
		++Count;
	}
	if (Count == 0) { return false; }
	OutAverage = Sum / static_cast<double>(Count);
	return true;
}

[[nodiscard]]
bool ShouldReverseKnotTangent(const UEdGraphNode* Node)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr || Knot->GetInputPin() == nullptr || Knot->GetOutputPin() == nullptr) { return false; }

	FVector2D AverageLeft;
	FVector2D AverageRight;
	const bool bLeftValid = TryAverageConnectedPinAnchor(*Knot->GetInputPin(), AverageLeft);
	const bool bRightValid = TryAverageConnectedPinAnchor(*Knot->GetOutputPin(), AverageRight);
	if (bLeftValid && bRightValid) { return AverageRight.X < AverageLeft.X; }
	const FVector2D Center = ResolvePinAnchor(*Knot->GetOutputPin());
	if (bLeftValid) { return Center.X < AverageLeft.X; }
	return bRightValid && AverageRight.X < Center.X;
}

[[nodiscard]]
bool PinsShareRenderedTerminal(const UEdGraphPin* First, const UEdGraphPin* Second)
{
	if (First == nullptr || Second == nullptr) { return false; }
	if (First == Second) { return true; }
	const UEdGraphNode* FirstNode = First->GetOwningNodeUnchecked();
	return FirstNode != nullptr && FirstNode == Second->GetOwningNodeUnchecked() && FirstNode->IsA<UK2Node_Knot>();
}

[[nodiscard]]
bool Overlaps(const UEdGraphNode& First, const UEdGraphNode& Second)
{
	const FVector2D FirstMin(First.NodePosX, First.NodePosY);
	const FVector2D SecondMin(Second.NodePosX, Second.NodePosY);
	const FVector2D FirstMax = FirstMin + ResolveNodeSize(First);
	const FVector2D SecondMax = SecondMin + ResolveNodeSize(Second);
	if (!(FirstMin.X < SecondMax.X - GeometryEpsilon && SecondMin.X < FirstMax.X - GeometryEpsilon
		  && FirstMin.Y < SecondMax.Y - GeometryEpsilon && SecondMin.Y < FirstMax.Y - GeometryEpsilon))
	{
		return false;
	}

	const UEdGraphNode* Knot = First.IsA<UK2Node_Knot>() ? &First : (Second.IsA<UK2Node_Knot>() ? &Second : nullptr);
	const UEdGraphNode* Semantic = Knot == &First ? &Second : (Knot == &Second ? &First : nullptr);
	if (Knot == nullptr || Semantic == nullptr || Semantic->IsA<UK2Node_Knot>()) { return true; }
	const double KnotCenterX = static_cast<double>(Knot->NodePosX) + RerouteKnotWidth * 0.5;
	for (const UEdGraphPin* KnotPin : Knot->Pins)
	{
		if (KnotPin == nullptr) { continue; }
		for (const UEdGraphPin* LinkedPin : KnotPin->LinkedTo)
		{
			if (LinkedPin != nullptr && LinkedPin->GetOwningNodeUnchecked() == Semantic
				&& LinkedPin->Direction != KnotPin->Direction
				&& FMath::IsNearlyEqual(KnotCenterX, ResolvePinAnchor(*LinkedPin).X, GeometryEpsilon))
			{
				return false;
			}
		}
	}
	return true;
}

[[nodiscard]]
double Cross(const FVector2D A, const FVector2D B, const FVector2D C)
{ return (B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X); }

[[nodiscard]]
bool SegmentsCrossProperly(const FVector2D A, const FVector2D B, const FVector2D C, const FVector2D D)
{
	const double First = Cross(A, B, C);
	const double Second = Cross(A, B, D);
	const double Third = Cross(C, D, A);
	const double Fourth = Cross(C, D, B);
	return ((First > GeometryEpsilon && Second < -GeometryEpsilon)
			|| (First < -GeometryEpsilon && Second > GeometryEpsilon))
		&& ((Third > GeometryEpsilon && Fourth < -GeometryEpsilon)
			|| (Third < -GeometryEpsilon && Fourth > GeometryEpsilon));
}

[[nodiscard]]
bool PointInsideNode(const FVector2D Point, const UEdGraphNode& Node)
{
	const FVector2D Minimum(Node.NodePosX, Node.NodePosY);
	const FVector2D Maximum = Minimum + ResolveNodeSize(Node);
	return Point.X > Minimum.X + GeometryEpsilon && Point.X < Maximum.X - GeometryEpsilon
		&& Point.Y > Minimum.Y + GeometryEpsilon && Point.Y < Maximum.Y - GeometryEpsilon;
}

[[nodiscard]]
bool SegmentPassesThroughNode(const FVector2D Start, const FVector2D End, const UEdGraphNode& Node)
{
	const FVector2D Minimum(Node.NodePosX, Node.NodePosY);
	const FVector2D Maximum = Minimum + ResolveNodeSize(Node);
	if (FMath::Max(Start.X, End.X) <= Minimum.X || FMath::Min(Start.X, End.X) >= Maximum.X
		|| FMath::Max(Start.Y, End.Y) <= Minimum.Y || FMath::Min(Start.Y, End.Y) >= Maximum.Y)
	{
		return false;
	}
	if (PointInsideNode((Start + End) * 0.5, Node)) { return true; }

	const FVector2D TopLeft = Minimum;
	const FVector2D TopRight(Maximum.X, Minimum.Y);
	const FVector2D BottomLeft(Minimum.X, Maximum.Y);
	const FVector2D BottomRight = Maximum;
	return SegmentsCrossProperly(Start, End, TopLeft, TopRight)
		|| SegmentsCrossProperly(Start, End, TopRight, BottomRight)
		|| SegmentsCrossProperly(Start, End, BottomRight, BottomLeft)
		|| SegmentsCrossProperly(Start, End, BottomLeft, TopLeft);
}

[[nodiscard]]
TArray<FEdgeSample> CaptureEdges(const UEdGraph& Graph)
{
	TArray<FEdgeSample> Edges;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || FK2RerouteRouter::IsGeneratedRerouteNode(Node)) { continue; }
		for (const UEdGraphPin* OutputPin : Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
			{
				if (LinkedPin == nullptr) { continue; }
				TSet<const UEdGraphPin*> Traversal;
				TArray<FVector2D> Waypoints;
				TArray<FResolvedLogicalPath> LogicalPaths;
				ResolveLogicalPaths(*LinkedPin, Traversal, Waypoints, LogicalPaths);
				for (const FResolvedLogicalPath& LogicalPath : LogicalPaths)
				{
					const UEdGraphPin* InputPin = LogicalPath.Target;
					const UEdGraphNode* InputNode = InputPin != nullptr ? InputPin->GetOwningNodeUnchecked() : nullptr;
					if (InputPin == nullptr || InputPin->Direction != EGPD_Input || InputNode == nullptr) { continue; }
					const bool bExecution = IsExecutionPin(*OutputPin) && IsExecutionPin(*InputPin);
					FEdgeSample& Edge = Edges.AddDefaulted_GetRef();
					Edge.Source = Node;
					Edge.Target = InputNode;
					Edge.OutputPin = OutputPin;
					Edge.InputPin = InputPin;
					Edge.Start = ResolvePinAnchor(*OutputPin);
					Edge.End = ResolvePinAnchor(*InputPin);
					TArray<FVector2D> LogicalPoints;
					LogicalPoints.Reserve(LogicalPath.Waypoints.Num() + 2);
					LogicalPoints.Add(Edge.Start);
					LogicalPoints.Append(LogicalPath.Waypoints);
					LogicalPoints.Add(Edge.End);
					Edge.RenderedPoints = FK2RerouteRouter::BuildRenderedPolyline(
						LogicalPoints, ShouldReverseKnotTangent(Node), ShouldReverseKnotTangent(InputNode)
					);
					Edge.bExecution = bExecution;
					Edge.bPreferredExecution = bExecution && IsPreferredExecutionPin(*OutputPin)
											&& IsPreferredExecutionPin(*InputPin);
				}
			}
		}
	}
	return Edges;
}

[[nodiscard]]
FGraphQualityMetrics MeasureQuality(const UEdGraph& Graph)
{
	FGraphQualityMetrics Metrics;
	TArray<const UEdGraphNode*> Nodes;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>() || FK2RerouteRouter::IsGeneratedRerouteNode(Node))
		{
			continue;
		}
		Nodes.Add(Node);
		Metrics.Positions.Add(Node, FVector2D(Node->NodePosX, Node->NodePosY));
		bool bHasExecutionOutput = false;
		bool bHasLinkedExecutionInput = false;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
			bHasExecutionOutput |= Pin->Direction == EGPD_Output;
			bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
		}
		if (bHasExecutionOutput && !bHasLinkedExecutionInput) { Metrics.ExecutionRoots.Add(Node); }
	}
	Metrics.NodeCount = Nodes.Num();

	for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			const UEdGraphNode& First = *Nodes[FirstIndex];
			const UEdGraphNode& Second = *Nodes[SecondIndex];
			if (Overlaps(First, Second))
			{
				++Metrics.NodeOverlapCount;
				const auto CentreInside = [](const UEdGraphNode& Knot, const UEdGraphNode& Other)
				{
					const FVector2D Centre = FVector2D(Knot.NodePosX, Knot.NodePosY) + ResolveNodeSize(Knot) * 0.5;
					const FVector2D Minimum(Other.NodePosX, Other.NodePosY);
					const FVector2D Maximum = Minimum + ResolveNodeSize(Other);
					return Centre.X > Minimum.X + GeometryEpsilon && Centre.X < Maximum.X - GeometryEpsilon
						&& Centre.Y > Minimum.Y + GeometryEpsilon && Centre.Y < Maximum.Y - GeometryEpsilon;
				};
				const bool bFirstKnot = First.IsA<UK2Node_Knot>();
				const bool bSecondKnot = Second.IsA<UK2Node_Knot>();
				Metrics.VisibleOverlapCount += (!bFirstKnot && !bSecondKnot)
													|| (bFirstKnot && CentreInside(First, Second))
													|| (bSecondKnot && CentreInside(Second, First))
												 ? 1
												 : 0;
				continue;
			}
			if (First.IsA<UK2Node_Knot>() || Second.IsA<UK2Node_Knot>()) { continue; }
			if (IsStackedInputSource(First) && IsStackedInputSource(Second)) { continue; }

			const FVector2D FirstPosition(First.NodePosX, First.NodePosY);
			const FVector2D SecondPosition(Second.NodePosX, Second.NodePosY);
			const FVector2D FirstSize = ResolveNodeSize(First);
			const FVector2D SecondSize = ResolveNodeSize(Second);
			const bool bVerticalRangesOverlap = FirstPosition.Y < SecondPosition.Y + SecondSize.Y - GeometryEpsilon
											 && SecondPosition.Y < FirstPosition.Y + FirstSize.Y - GeometryEpsilon;
			if (!bVerticalRangesOverlap) { continue; }

			double HorizontalGap = DBL_MAX;
			if (FirstPosition.X + FirstSize.X <= SecondPosition.X + GeometryEpsilon)
			{
				HorizontalGap = SecondPosition.X - (FirstPosition.X + FirstSize.X);
			}
			else if (SecondPosition.X + SecondSize.X <= FirstPosition.X + GeometryEpsilon)
			{
				HorizontalGap = FirstPosition.X - (SecondPosition.X + SecondSize.X);
			}
			if (HorizontalGap < LayoutCellSize - GeometryEpsilon)
			{
				++Metrics.InsufficientHorizontalNodeGapCount;
				Metrics.InsufficientHorizontalNodeGaps.Add(
					FString::Printf(TEXT("%s <-> %s has %.0f horizontal units"), *First.GetName(), *Second.GetName(), HorizontalGap)
				);
			}
		}
	}

	const TArray<FEdgeSample> Edges = CaptureEdges(Graph);
	for (const FEdgeSample& Edge : Edges)
	{
		if (Edge.bExecution && Edge.End.X < Edge.Start.X - GeometryEpsilon) { ++Metrics.BackwardExecutionEdgeCount; }
		const bool bInputWire = IsInputWire(*Edge.OutputPin, *Edge.InputPin);
		if (!Edge.bExecution && !bInputWire)
		{
			const double BackwardDistance = FMath::Max(0.0, Edge.Start.X - Edge.End.X);
			Metrics.BackwardDataDistance += BackwardDistance;
			Metrics.BackwardDataEdgeCount += BackwardDistance > GeometryEpsilon ? 1 : 0;
		}
		if (Edge.bPreferredExecution)
		{
			const double VerticalError = FMath::Abs(Edge.End.Y - Edge.Start.Y);
			Metrics.PreferredExecutionVerticalError += VerticalError;
			if (VerticalError > GeometryEpsilon) { ++Metrics.NonStraightPreferredExecutionEdgeCount; }
			if (VerticalError <= GeometryEpsilon && !Edge.Source->IsA<UK2Node_Knot>() && !Edge.Target->IsA<UK2Node_Knot>()
				&& Edge.End.X >= Edge.Start.X && Edge.End.X - Edge.Start.X < LayoutCellSize - GeometryEpsilon)
			{
				++Metrics.InsufficientStraightExecutionGapCount;
				Metrics.InsufficientStraightExecutionGaps.Add(
					FString::Printf(
						TEXT(
							"%s.%s -> %s.%s has %.0f units between execution pins "
							"(source x=%.0f width=%.0f pin-x=%.0f; target x=%.0f pin-x=%.0f)"
						),
						*Edge.Source->GetName(),
						*Edge.OutputPin->PinName.ToString(),
						*Edge.Target->GetName(),
						*Edge.InputPin->PinName.ToString(),
						Edge.End.X - Edge.Start.X,
						static_cast<double>(Edge.Source->NodePosX),
						ResolveNodeSize(*Edge.Source).X,
						Edge.Start.X,
						static_cast<double>(Edge.Target->NodePosX),
						Edge.End.X
					)
				);
			}
		}

		for (const UEdGraphNode* Node : Nodes)
		{
			if (bInputWire || Node == Edge.Source || Node == Edge.Target) { continue; }
			for (int32 PointIndex = 1; PointIndex < Edge.RenderedPoints.Num(); ++PointIndex)
			{
				if (SegmentPassesThroughNode(Edge.RenderedPoints[PointIndex - 1], Edge.RenderedPoints[PointIndex], *Node))
				{
					++Metrics.WireThroughNodeCount;
					TArray<FString> RenderedPointDescriptions;
					RenderedPointDescriptions.Reserve(Edge.RenderedPoints.Num());
					for (const FVector2D Point : Edge.RenderedPoints)
					{
						RenderedPointDescriptions.Add(FString::Printf(TEXT("(%.0f,%.0f)"), Point.X, Point.Y));
					}
					const FVector2D ObstacleSize = ResolveNodeSize(*Node);
					Metrics.WiresThroughNodes.Add(
						FString::Printf(
							TEXT(
								"%s.%s -> %s.%s passes through %s at (%d,%d;%.0fx%.0f); "
								"rendered path=%s"
							),
							*Edge.Source->GetName(),
							*Edge.OutputPin->PinName.ToString(),
							*Edge.Target->GetName(),
							*Edge.InputPin->PinName.ToString(),
							*Node->GetName(),
							Node->NodePosX,
							Node->NodePosY,
							ObstacleSize.X,
							ObstacleSize.Y,
							*FString::Join(RenderedPointDescriptions, TEXT("->"))
						)
					);
					break;
				}
			}
		}
	}

	for (int32 FirstIndex = 0; FirstIndex < Edges.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Edges.Num(); ++SecondIndex)
		{
			const FEdgeSample& First = Edges[FirstIndex];
			const FEdgeSample& Second = Edges[SecondIndex];
			if (First.Target == Second.Target
				&& (IsTargetInputWire(*First.OutputPin, *First.InputPin)
					|| IsTargetInputWire(*Second.OutputPin, *Second.InputPin)))
			{
				continue;
			}
			TArray<FVector2D, TInlineAllocator<2>> IgnoredSharedTerminals;
			const auto AddIgnoredTerminal = [&IgnoredSharedTerminals](const FVector2D& Terminal)
			{
				if (!IgnoredSharedTerminals.ContainsByPredicate([&Terminal](const FVector2D& Existing)
																{ return Existing.Equals(Terminal); }))
				{
					IgnoredSharedTerminals.Add(Terminal);
				}
			};
			if (PinsShareRenderedTerminal(First.OutputPin, Second.OutputPin)) { AddIgnoredTerminal(First.Start); }
			if (PinsShareRenderedTerminal(First.OutputPin, Second.InputPin)) { AddIgnoredTerminal(First.Start); }
			if (PinsShareRenderedTerminal(First.InputPin, Second.OutputPin)) { AddIgnoredTerminal(First.End); }
			if (PinsShareRenderedTerminal(First.InputPin, Second.InputPin)) { AddIgnoredTerminal(First.End); }
			if (FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(
					First.RenderedPoints, Second.RenderedPoints, IgnoredSharedTerminals
				))
			{
				if (First.bExecution || Second.bExecution)
				{
					++Metrics.ExecutionCrossingCount;
					Metrics.ExecutionOnlyCrossingCount += First.bExecution && Second.bExecution ? 1 : 0;
					Metrics.ExecutionCrossings.Add(
						FString::Printf(
							TEXT("%s.%s -> %s.%s crosses %s.%s -> %s.%s"),
							*First.Source->GetName(),
							*First.OutputPin->PinName.ToString(),
							*First.Target->GetName(),
							*First.InputPin->PinName.ToString(),
							*Second.Source->GetName(),
							*Second.OutputPin->PinName.ToString(),
							*Second.Target->GetName(),
							*Second.InputPin->PinName.ToString()
						)
					);
				}
				else
				{
					++Metrics.DataCrossingCount;
					Metrics.DataCrossings.Add(
						FString::Printf(
							TEXT("%s.%s -> %s.%s crosses %s.%s -> %s.%s"),
							*First.Source->GetName(),
							*First.OutputPin->PinName.ToString(),
							*First.Target->GetName(),
							*First.InputPin->PinName.ToString(),
							*Second.Source->GetName(),
							*Second.OutputPin->PinName.ToString(),
							*Second.Target->GetName(),
							*Second.InputPin->PinName.ToString()
						)
					);
				}
			}
		}
	}
	return Metrics;
}

[[nodiscard]]
bool BuildFormattingScope(UEdGraph& Graph, TSet<UEdGraphNode*>& OutScope, int32& OutRealNodeCount)
{
	OutScope.Reset();
	OutRealNodeCount = 0;
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return false; }
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		if (Node->IsA<UEdGraphNode_Comment>())
		{
			OutScope.Add(Node);
			continue;
		}
		if (!Node->IsA<UK2Node>()) { return false; }
		OutScope.Add(Node);
		++OutRealNodeCount;
	}
	return OutRealNodeCount >= 2;
}

[[nodiscard]]
UEdGraph* FindDuplicatedGraph(UBlueprint& DuplicateBlueprint, const UEdGraph& SourceGraph)
{
	TArray<UEdGraph*> DuplicateGraphs;
	DuplicateBlueprint.GetAllGraphs(DuplicateGraphs);
	if (SourceGraph.GraphGuid.IsValid())
	{
		if (UEdGraph** Match = DuplicateGraphs.FindByPredicate(
				[&SourceGraph](const UEdGraph* Candidate)
				{ return Candidate != nullptr && Candidate->GraphGuid == SourceGraph.GraphGuid; }
			))
		{
			return *Match;
		}
	}

	if (UEdGraph** Match = DuplicateGraphs.FindByPredicate(
			[&SourceGraph](const UEdGraph* Candidate)
			{
				return Candidate != nullptr && Candidate->GetFName() == SourceGraph.GetFName()
					&& Candidate->GetClass() == SourceGraph.GetClass();
			}
		))
	{
		return *Match;
	}
	return nullptr;
}

[[nodiscard]]
UFormatterSettings* MakeCorpusSettings(const bool bCanonicalReflow)
{
	UFormatterSettings* Settings = NewObject<UFormatterSettings>(GetTransientPackage());
	Settings->bEnableK2Formatter = true;
	Settings->bUseProjectFormattingStyle = bCanonicalReflow;
	Settings->bEnableHybridGridSnap = true;
	Settings->K2LayoutMode = bCanonicalReflow ? EGraphFormatterK2LayoutMode::FullReflow
											  : EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	Settings->K2LayoutCellSize = static_cast<int32>(LayoutCellSize);
	Settings->K2OrderingSweeps = 8;
	Settings->K2RoutingPlanningWorkBudget = 1000000;
	Settings->K2HorizontalSpacing = 160;
	Settings->K2VerticalSpacing = 96;
	Settings->K2BranchSpacing = 96;
	Settings->K2ComponentSpacing = 256;
	Settings->K2PureHorizontalSpacing = 80;
	Settings->K2PureVerticalSpacing = 48;
	Settings->K2CommentPadding = 64;
	Settings->K2ObstacleClearance = 48;
	Settings->K2RoutingChannelSpacing = 32;
	Settings->K2MaxGeneratedKnots = 6;
	Settings->K2LongDataWireRankThreshold = 3;
	Settings->bRouteDataWires = true;
	return Settings;
}

[[nodiscard]]
bool IsSuccessfulFormatStatus(const EK2FormatStatus Status)
{ return Status == EK2FormatStatus::Formatted || Status == EK2FormatStatus::NoChanges; }

FString DescribeResult(const FK2FormatResult& Result)
{
	FString Description = Result.Message;
	if (!Result.Diagnostics.IsEmpty())
	{
		Description += TEXT(" Diagnostics: ") + FString::Join(Result.Diagnostics, TEXT(" | "));
	}
	return Description;
}

void VerifyRootPreservation(
	FAutomationTestBase& Test, const FString& Context, const FGraphQualityMetrics& Before, const FGraphQualityMetrics& After
)
{
	TArray<double> OriginalRootXs;
	for (const UEdGraphNode* Root : Before.ExecutionRoots)
	{
		const FVector2D* BeforePosition = Before.Positions.Find(Root);
		if (BeforePosition != nullptr) { OriginalRootXs.Add(BeforePosition->X); }
	}
	OriginalRootXs.Sort();
	if (!OriginalRootXs.IsEmpty())
	{
		const int32 Middle = OriginalRootXs.Num() / 2;
		const double MedianRootX = OriginalRootXs.Num() % 2 == 0
									 ? (OriginalRootXs[Middle - 1] + OriginalRootXs[Middle]) * 0.5
									 : OriginalRootXs[Middle];
		const double SharedRootColumn = FMath::GridSnap(MedianRootX, LayoutCellSize);
		double BeforeDeviation = 0.0;
		double AfterDeviation = 0.0;
		for (const UEdGraphNode* Root : Before.ExecutionRoots)
		{
			BeforeDeviation =
				FMath::Max(BeforeDeviation, FMath::Abs(Before.Positions.FindChecked(Root).X - SharedRootColumn));
			AfterDeviation = FMath::Max(AfterDeviation, FMath::Abs(After.Positions.FindChecked(Root).X - SharedRootColumn));
		}
		Test.TestTrue(
			*FString::Printf(TEXT("%s: execution roots move no farther from the shared major-grid column"), *Context),
			AfterDeviation <= BeforeDeviation + GeometryEpsilon
		);
	}

	int32 RootOrderInversions = 0;
	for (int32 FirstIndex = 0; FirstIndex < Before.ExecutionRoots.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Before.ExecutionRoots.Num(); ++SecondIndex)
		{
			const UEdGraphNode* First = Before.ExecutionRoots[FirstIndex];
			const UEdGraphNode* Second = Before.ExecutionRoots[SecondIndex];
			const double BeforeDelta = Before.Positions.FindChecked(First).Y - Before.Positions.FindChecked(Second).Y;
			const double AfterDelta = After.Positions.FindChecked(First).Y - After.Positions.FindChecked(Second).Y;
			if (FMath::Abs(BeforeDelta) > GeometryEpsilon && BeforeDelta * AfterDelta < -GeometryEpsilon)
			{
				++RootOrderInversions;
			}
		}
	}
	Test.TestEqual(
		*FString::Printf(TEXT("%s: execution-root top-to-bottom order is preserved"), *Context), RootOrderInversions, 0
	);
}

[[nodiscard]]
FReadabilityScoreTerms MakeScoreTerms(const FGraphQualityMetrics& Metrics)
{
	FReadabilityScoreTerms Terms;
	Terms.ExecutionExecutionCrossings = Metrics.ExecutionOnlyCrossingCount;
	Terms.DataExecutionCrossings = Metrics.ExecutionCrossingCount - Metrics.ExecutionOnlyCrossingCount;
	Terms.DataDataCrossings = Metrics.DataCrossingCount;
	Terms.OverlapPairs = Metrics.VisibleOverlapCount;
	Terms.WiresThroughNodes = Metrics.WireThroughNodeCount;
	Terms.BackwardExecutionEdges = Metrics.BackwardExecutionEdgeCount;
	Terms.NonStraightPreferredExecutionEdges = Metrics.NonStraightPreferredExecutionEdgeCount;
	Terms.InsufficientGaps = Metrics.InsufficientHorizontalNodeGapCount + Metrics.InsufficientStraightExecutionGapCount;
	Terms.BackwardDataEdges = Metrics.BackwardDataEdgeCount;
	Terms.BackwardDataDistance = Metrics.BackwardDataDistance;
	return Terms;
}

/** Crossings are a soft cost: any crossing a format adds must be paid for by other readability gains. */
void VerifyCrossingsArePaidFor(
	FAutomationTestBase& Test,
	const FString& Context,
	const TCHAR* Stage,
	const FGraphQualityMetrics& Before,
	const FGraphQualityMetrics& After
)
{
	int32 NewCrossingPairs = 0;
	for (const FString& Crossing : After.ExecutionCrossings)
	{
		NewCrossingPairs += Before.ExecutionCrossings.Contains(Crossing) ? 0 : 1;
	}
	for (const FString& Crossing : After.DataCrossings)
	{
		NewCrossingPairs += Before.DataCrossings.Contains(Crossing) ? 0 : 1;
	}
	const FCrossingTradeoff Tradeoff =
		EvaluateCrossingTradeoff(MakeScoreTerms(Before), MakeScoreTerms(After), NewCrossingPairs, LayoutCellSize);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: %s crossings are paid for by other readability gains"), *Context, Stage),
		Tradeoff.IsAccepted()
	);
	if (Tradeoff.bApplies)
	{
		Test.AddInfo(FString::Printf(TEXT("%s %s crossing tradeoff: %s"), *Context, Stage, *Tradeoff.Describe()));
	}
	if (!Tradeoff.IsAccepted())
	{
		for (const FString& Crossing : After.ExecutionCrossings)
		{
			if (!Before.ExecutionCrossings.Contains(Crossing))
			{
				Test.AddInfo(FString::Printf(TEXT("%s %s new crossing: %s"), *Context, Stage, *Crossing));
			}
		}
		for (const FString& Crossing : After.DataCrossings)
		{
			if (!Before.DataCrossings.Contains(Crossing))
			{
				Test.AddInfo(FString::Printf(TEXT("%s %s new data crossing: %s"), *Context, Stage, *Crossing));
			}
		}
	}
}

void VerifyReadabilityDoesNotRegress(
	FAutomationTestBase& Test,
	const FString& Context,
	const FGraphQualityMetrics& Before,
	const FGraphQualityMetrics& After,
	const bool bTidyFromDocument = false
)
{
	Test.TestTrue(
		*FString::Printf(TEXT("%s: node overlaps do not increase"), *Context), After.NodeOverlapCount <= Before.NodeOverlapCount
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: sub-cell horizontal semantic-node gaps do not increase"), *Context),
		After.InsufficientHorizontalNodeGapCount <= Before.InsufficientHorizontalNodeGapCount
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: backward execution edges do not increase"), *Context),
		After.BackwardExecutionEdgeCount <= Before.BackwardExecutionEdgeCount
	);
	const int32 AllowedBackwardDataIncrease = FMath::Max(1, Before.BackwardDataEdgeCount / 4);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: backward data edges do not materially increase"), *Context),
		After.BackwardDataEdgeCount <= Before.BackwardDataEdgeCount + AllowedBackwardDataIncrease
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: backward data distance does not materially increase"), *Context),
		After.BackwardDataDistance <= Before.BackwardDataDistance * 1.25 + LayoutCellSize * 2.0 + GeometryEpsilon
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: preferred execution bends do not increase"), *Context),
		After.NonStraightPreferredExecutionEdgeCount <= Before.NonStraightPreferredExecutionEdgeCount
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: preferred execution vertical error does not materially increase"), *Context),
		After.PreferredExecutionVerticalError <= Before.PreferredExecutionVerticalError + LayoutCellSize + GeometryEpsilon
	);
	VerifyCrossingsArePaidFor(Test, Context, TEXT("formatted"), Before, After);
	// Tidy from Document (owner, 2026-12-02, "accept"): a rebuilt section may add wires under nodes only when it
	// removes more overlaps plus bent main wires than it adds wires under nodes.
	const int32 AddedUnder = After.WireThroughNodeCount - Before.WireThroughNodeCount;
	const int32 RemovedOverlapsAndBends =
		(Before.NodeOverlapCount - After.NodeOverlapCount)
		+ (Before.NonStraightPreferredExecutionEdgeCount - After.NonStraightPreferredExecutionEdgeCount);
	const bool bPaidTrade = bTidyFromDocument && AddedUnder > 0 && RemovedOverlapsAndBends > AddedUnder;
	if (bPaidTrade)
	{
		Test.AddInfo(
			FString::Printf(
				TEXT("%s: %d more wire(s) under nodes, paid for by %d fewer overlaps plus bent main wires"),
				*Context,
				AddedUnder,
				RemovedOverlapsAndBends
			)
		);
	}
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: wires passing under nodes do not increase%s"),
			*Context,
			bTidyFromDocument ? TEXT(" unless paid for by fewer overlaps plus bent main wires") : TEXT("")
		),
		AddedUnder <= 0 || bPaidTrade
	);
	if (After.WireThroughNodeCount > Before.WireThroughNodeCount)
	{
		for (const FString& WireThroughNode : After.WiresThroughNodes)
		{
			Test.AddInfo(FString::Printf(TEXT("%s wire-under-node after format: %s"), *Context, *WireThroughNode));
		}
	}
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: formatting does not introduce another sub-cell gap on a straight primary execution edge"), *Context
		),
		After.InsufficientStraightExecutionGapCount <= Before.InsufficientStraightExecutionGapCount
	);
}

void VerifyHumanMovementBudget(
	FAutomationTestBase& Test, const FString& Context, const FGraphQualityMetrics& Before, const FGraphQualityMetrics& After
)
{
	TSet<const UEdGraphNode*> AuthoredNodes;
	for (const TPair<const UEdGraphNode*, FVector2D>& Pair : Before.Positions)
	{
		if (Pair.Key != nullptr) { AuthoredNodes.Add(Pair.Key); }
	}

	// Preserve mode deliberately aligns execution roots to one major-grid column. That operation is
	// a coherent paragraph translation, not destruction of the internal mental map, so measure each
	// node relative to the expected translation of its execution-connected paragraph. Pure provider
	// trees inherit the translation only when all already-classified neighbours agree.
	TMap<const UEdGraphNode*, double> ExpectedHorizontalTranslations;
	TArray<double> RootXs;
	for (const UEdGraphNode* Root : Before.ExecutionRoots)
	{
		const FVector2D* Position = Before.Positions.Find(Root);
		if (Position != nullptr) { RootXs.Add(Position->X); }
	}
	if (!RootXs.IsEmpty())
	{
		RootXs.Sort();
		const int32 Middle = RootXs.Num() / 2;
		const double MedianRootX = RootXs.Num() % 2 == 0 ? (RootXs[Middle - 1] + RootXs[Middle]) * 0.5 : RootXs[Middle];
		const double SharedRootColumn = FMath::GridSnap(MedianRootX, LayoutCellSize);
		for (const UEdGraphNode* Root : Before.ExecutionRoots)
		{
			const FVector2D* RootPosition = Before.Positions.Find(Root);
			if (RootPosition == nullptr) { continue; }
			const double Translation = SharedRootColumn - RootPosition->X;
			const FVector2D* AfterRootPosition = After.Positions.Find(Root);
			if (AfterRootPosition == nullptr
				|| !FMath::IsNearlyEqual(AfterRootPosition->X - RootPosition->X, Translation, GeometryEpsilon))
			{
				continue;
			}
			TArray<const UEdGraphNode*> Pending{ Root };
			for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
			{
				const UEdGraphNode* Current = Pending[PendingIndex];
				if (Current == nullptr || ExpectedHorizontalTranslations.Contains(Current)) { continue; }
				ExpectedHorizontalTranslations.Add(Current, Translation);
				for (const UEdGraphPin* Pin : Current->Pins)
				{
					if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
					for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
					{
						const UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked()
																			  : nullptr;
						if (LinkedNode != nullptr && AuthoredNodes.Contains(LinkedNode))
						{
							Pending.AddUnique(LinkedNode);
						}
					}
				}
			}
		}

		for (int32 Pass = 0; Pass < Before.NodeCount; ++Pass)
		{
			bool bAssignedInPass = false;
			for (const TPair<const UEdGraphNode*, FVector2D>& Pair : Before.Positions)
			{
				const UEdGraphNode* Node = Pair.Key;
				if (Node == nullptr || ExpectedHorizontalTranslations.Contains(Node)) { continue; }
				bool bHasExecutionPort = false;
				TOptional<double> AgreedTranslation;
				bool bAmbiguous = false;
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (Pin == nullptr) { continue; }
					bHasExecutionPort |= IsExecutionPin(*Pin);
					for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
					{
						const UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked()
																			  : nullptr;
						const double* LinkedTranslation = ExpectedHorizontalTranslations.Find(LinkedNode);
						if (LinkedTranslation == nullptr) { continue; }
						if (!AgreedTranslation.IsSet()) { AgreedTranslation = *LinkedTranslation; }
						else if (!FMath::IsNearlyEqual(AgreedTranslation.GetValue(), *LinkedTranslation, GeometryEpsilon))
						{
							bAmbiguous = true;
						}
					}
				}
				if (!bHasExecutionPort && AgreedTranslation.IsSet() && !bAmbiguous)
				{
					ExpectedHorizontalTranslations.Add(Node, AgreedTranslation.GetValue());
					bAssignedInPass = true;
				}
			}
			if (!bAssignedInPass) { break; }
		}
	}

	int32 LargeMovementCount = 0;
	TArray<FString> LargeMovements;
	double MaximumNormalizedMovement = 0.0;
	const UEdGraphNode* FurthestMovedNode = nullptr;
	bool bLargeMovementsAreForwardWithLocalVerticalDrift = true;
	const double LocalMovementRadius = LayoutCellSize * 1.5;
	for (const TPair<const UEdGraphNode*, FVector2D>& Pair : Before.Positions)
	{
		const FVector2D* AfterPosition = After.Positions.Find(Pair.Key);
		FVector2D TranslationNormalizedPosition = AfterPosition != nullptr ? *AfterPosition : Pair.Value;
		if (const double* Translation = ExpectedHorizontalTranslations.Find(Pair.Key))
		{
			TranslationNormalizedPosition.X -= *Translation;
		}
		const double NormalizedMovement =
			AfterPosition != nullptr ? FVector2D::Distance(Pair.Value, TranslationNormalizedPosition) : 0.0;
		if (NormalizedMovement > MaximumNormalizedMovement)
		{
			MaximumNormalizedMovement = NormalizedMovement;
			FurthestMovedNode = Pair.Key;
		}
		if (NormalizedMovement > LocalMovementRadius + GeometryEpsilon)
		{
			++LargeMovementCount;
			const FVector2D Delta = TranslationNormalizedPosition - Pair.Value;
			const FVector2D AuthoredDelta = AfterPosition != nullptr ? *AfterPosition - Pair.Value : FVector2D::ZeroVector;
			bLargeMovementsAreForwardWithLocalVerticalDrift &= AuthoredDelta.X >= -GeometryEpsilon
															&& FMath::Abs(AuthoredDelta.Y)
																   <= LocalMovementRadius + GeometryEpsilon;
			LargeMovements.Add(
				FString::Printf(
					TEXT("%s [%s]: (%.0f, %.0f) -> (%.0f, %.0f), normalized delta=(%.0f, %.0f), distance=%.1f"),
					*Pair.Key->GetNodeTitle(ENodeTitleType::ListView).ToString(),
					*Pair.Key->GetName(),
					Pair.Value.X,
					Pair.Value.Y,
					AfterPosition->X,
					AfterPosition->Y,
					Delta.X,
					Delta.Y,
					FVector2D::Distance(Pair.Value, TranslationNormalizedPosition)
				)
			);
		}
	}
	const bool bHasMeasuredImprovement =
		After.NodeOverlapCount < Before.NodeOverlapCount
		|| After.BackwardExecutionEdgeCount < Before.BackwardExecutionEdgeCount
		|| After.BackwardDataEdgeCount < Before.BackwardDataEdgeCount
		|| After.BackwardDataDistance + LayoutCellSize < Before.BackwardDataDistance
		|| After.NonStraightPreferredExecutionEdgeCount < Before.NonStraightPreferredExecutionEdgeCount
		|| After.ExecutionCrossingCount < Before.ExecutionCrossingCount
		|| After.DataCrossingCount < Before.DataCrossingCount || After.WireThroughNodeCount < Before.WireThroughNodeCount
		|| After.InsufficientHorizontalNodeGapCount < Before.InsufficientHorizontalNodeGapCount
		|| After.InsufficientStraightExecutionGapCount < Before.InsufficientStraightExecutionGapCount;
	bool bPreservesHorizontalOrder = true;
	for (const TPair<const UEdGraphNode*, FVector2D>& Left : Before.Positions)
	{
		const FVector2D* LeftAfter = After.Positions.Find(Left.Key);
		if (LeftAfter == nullptr) { continue; }
		for (const TPair<const UEdGraphNode*, FVector2D>& Right : Before.Positions)
		{
			if (Left.Value.X + GeometryEpsilon >= Right.Value.X) { continue; }
			const FVector2D* RightAfter = After.Positions.Find(Right.Key);
			if (RightAfter == nullptr) { continue; }
			const FVector2D LeftSize = ResolveNodeSize(*Left.Key);
			const FVector2D RightSize = ResolveNodeSize(*Right.Key);
			const bool bAuthoredRowsOverlap = Left.Value.Y < Right.Value.Y + RightSize.Y - GeometryEpsilon
										   && Right.Value.Y < Left.Value.Y + LeftSize.Y - GeometryEpsilon;
			const bool bCandidateRowsOverlap = LeftAfter->Y < RightAfter->Y + RightSize.Y - GeometryEpsilon
											&& RightAfter->Y < LeftAfter->Y + LeftSize.Y - GeometryEpsilon;
			if ((bAuthoredRowsOverlap || bCandidateRowsOverlap) && LeftAfter->X > RightAfter->X + GeometryEpsilon)
			{
				bPreservesHorizontalOrder = false;
				break;
			}
		}
		if (!bPreservesHorizontalOrder) { break; }
	}
	const bool bOrderPreservingHorizontalSpacingExpansion =
		bHasMeasuredImprovement && bLargeMovementsAreForwardWithLocalVerticalDrift && bPreservesHorizontalOrder;
	const int32 OriginalStructuralDefectCount = Before.NodeOverlapCount + Before.ExecutionCrossingCount
											  + Before.WireThroughNodeCount;
	const bool bDenseCrossingField = Before.ExecutionCrossingCount * 4 > Before.NodeCount
								  && Before.WireThroughNodeCount * 4 > Before.NodeCount
								  && OriginalStructuralDefectCount * 4 >= Before.NodeCount * 3;
	const bool bSeverelyTangled = Before.NodeOverlapCount > Before.NodeCount * 2
							   || Before.ExecutionCrossingCount > Before.NodeCount * 2
							   || Before.WireThroughNodeCount > Before.NodeCount * 2 || bDenseCrossingField;
	const double MaximumAuthoredMovementRadius = LayoutCellSize * 12.0;
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: no authored node walks more than %.0f units beyond its paragraph translation%s%s%s"),
			*Context,
			MaximumAuthoredMovementRadius,
			bSeverelyTangled ? TEXT(" unless the source graph is severely tangled") : TEXT(""),
			bOrderPreservingHorizontalSpacingExpansion ? TEXT(" unless a checked forward-only spacing expansion is used")
													   : TEXT(""),
			!bSeverelyTangled && !bOrderPreservingHorizontalSpacingExpansion && FurthestMovedNode != nullptr
				? *FString::Printf(TEXT("; furthest was %s at %.0f"), *FurthestMovedNode->GetName(), MaximumNormalizedMovement)
				: TEXT("")
		),
		bSeverelyTangled || bOrderPreservingHorizontalSpacingExpansion
			|| MaximumNormalizedMovement <= MaximumAuthoredMovementRadius + GeometryEpsilon
	);
	const double AllowedLargeMovementFraction = bHasMeasuredImprovement ? 0.65 : 0.35;
	const int32 AllowedLargeMovementCount =
		bHasMeasuredImprovement && bSeverelyTangled
			? Before.NodeCount
			: (bHasMeasuredImprovement
				   ? FMath::Max(3, FMath::CeilToInt(Before.NodeCount * AllowedLargeMovementFraction))
				   : FMath::Max(1, FMath::FloorToInt(Before.NodeCount * AllowedLargeMovementFraction)));
	const bool bWithinMovementBudget = LargeMovementCount <= AllowedLargeMovementCount
									|| bOrderPreservingHorizontalSpacingExpansion;
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: authored movement stays local (%d of %d nodes may move beyond the %.0f-unit local radius%s%s)"),
			*Context,
			AllowedLargeMovementCount,
			Before.NodeCount,
			LocalMovementRadius,
			bHasMeasuredImprovement && bSeverelyTangled ? TEXT(" because severe tangling was measurably reduced")
			: bHasMeasuredImprovement                   ? TEXT(" because readability improved")
														: TEXT(""),
			bOrderPreservingHorizontalSpacingExpansion
				? TEXT("; an order-preserving horizontal spacing expansion is also allowed")
				: TEXT("")
		),
		bWithinMovementBudget
	);
	if (!bWithinMovementBudget)
	{
		LargeMovements.Sort();
		for (const FString& Movement : LargeMovements)
		{
			Test.AddInfo(FString::Printf(TEXT("%s movement: %s"), *Context, *Movement));
		}
	}
}

[[nodiscard]]
bool IsTidyFromDocumentEnabled()
{
	const IConsoleVariable* Variable =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.TidyFromDocument"));
	return Variable != nullptr && Variable->GetInt() != 0;
}

/**
 * Tidy from Document (Docs/FORMATTING_STYLES.md) moves each section as one block, so the old local movement
 * budget does not apply. Its contract: per wired section, the authored top-left start event (the anchor) ends
 * within half a cell of its authored X, or lined up on another start event's X, and never more than half a
 * cell above its authored Y (blocks keep the authored top-to-bottom order and only move down).
 */
void VerifyTidyBlockPlacement(
	FAutomationTestBase& Test, const FString& Context, const FGraphQualityMetrics& Before, const FGraphQualityMetrics& After
)
{
	TMap<const UEdGraphNode*, const UEdGraphNode*> Parent;
	const auto Find = [&Parent](const UEdGraphNode* Node)
	{
		while (Parent.FindChecked(Node) != Node)
		{
			Node = Parent.FindChecked(Node);
		}
		return Node;
	};
	TArray<const UEdGraphNode*> Pending;
	for (const TPair<const UEdGraphNode*, FVector2D>& Pair : Before.Positions)
	{
		if (Pair.Key != nullptr && !Parent.Contains(Pair.Key))
		{
			Parent.Add(Pair.Key, Pair.Key);
			Pending.Add(Pair.Key);
		}
	}
	// Sections are joined by any wire, through reroutes.
	for (int32 Index = 0; Index < Pending.Num(); ++Index)
	{
		const UEdGraphNode* Node = Pending[Index];
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr) { continue; }
			for (const UEdGraphPin* Linked : Pin->LinkedTo)
			{
				const UEdGraphNode* Other = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
				if (Other == nullptr) { continue; }
				if (!Parent.Contains(Other))
				{
					Parent.Add(Other, Other);
					Pending.Add(Other);
				}
				const UEdGraphNode* A = Find(Node);
				const UEdGraphNode* B = Find(Other);
				if (A != B) { Parent[B] = A; }
			}
		}
	}
	TMap<const UEdGraphNode*, const UEdGraphNode*> Anchors;
	for (const UEdGraphNode* Root : Before.ExecutionRoots)
	{
		const FVector2D* Position = Before.Positions.Find(Root);
		if (Position == nullptr || !After.Positions.Contains(Root)) { continue; }
		const UEdGraphNode*& Anchor = Anchors.FindOrAdd(Find(Root), nullptr);
		const FVector2D* AnchorPosition = Anchor != nullptr ? Before.Positions.Find(Anchor) : nullptr;
		if (AnchorPosition == nullptr || Position->Y < AnchorPosition->Y
			|| (Position->Y == AnchorPosition->Y && Position->X < AnchorPosition->X))
		{
			Anchor = Root;
		}
	}
	const double Tolerance = LayoutCellSize * 0.5 + GeometryEpsilon;
	for (const TPair<const UEdGraphNode*, const UEdGraphNode*>& Pair : Anchors)
	{
		const FVector2D Authored = Before.Positions.FindChecked(Pair.Value);
		const FVector2D Formatted = After.Positions.FindChecked(Pair.Value);
		bool bLinedUp = false;
		for (const UEdGraphNode* Other : Before.ExecutionRoots)
		{
			const FVector2D* OtherPosition = Other != Pair.Value ? After.Positions.Find(Other) : nullptr;
			bLinedUp |= OtherPosition != nullptr && FMath::IsNearlyEqual(OtherPosition->X, Formatted.X, GeometryEpsilon);
		}
		Test.TestTrue(
			*FString::Printf(
				TEXT("%s: section start '%s' stays on its authored column or lines up with another start ((%.0f, %.0f) -> (%.0f, %.0f))"),
				*Context,
				*Pair.Value->GetName(),
				Authored.X,
				Authored.Y,
				Formatted.X,
				Formatted.Y
			),
			FMath::Abs(Formatted.X - Authored.X) <= Tolerance || bLinedUp
		);
		Test.TestTrue(
			*FString::Printf(
				TEXT("%s: section start '%s' does not move up (%.0f -> %.0f)"),
				*Context,
				*Pair.Value->GetName(),
				Authored.Y,
				Formatted.Y
			),
			Formatted.Y >= Authored.Y - Tolerance
		);
	}
}

void VerifyTidyMovement(
	FAutomationTestBase& Test, const FString& Context, const FGraphQualityMetrics& Before, const FGraphQualityMetrics& After
)
{
	if (IsTidyFromDocumentEnabled()) { VerifyTidyBlockPlacement(Test, Context, Before, After); }
	else
	{
		VerifyHumanMovementBudget(Test, Context, Before, After);
	}
}

void VerifyFormattedSemanticNodeXGrid(
	FAutomationTestBase& Test,
	const FString& Context,
	const UEdGraph& Graph,
	const FGraphQualityMetrics& Before,
	const FK2FormatResult& Result
)
{
	if (Result.Status != EK2FormatStatus::Formatted) { return; }

	const int32 MajorGridSize = FMath::RoundToInt(LayoutCellSize);
	constexpr int32 MicrogridSize = 16;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>() || Node->IsA<UK2Node_Knot>()) { continue; }
		const FVector2D* OriginalPosition = Before.Positions.Find(Node);
		if (OriginalPosition != nullptr && Node->NodePosX == FMath::RoundToInt(OriginalPosition->X)
			&& Node->NodePosY == FMath::RoundToInt(OriginalPosition->Y))
		{
			continue;
		}
		// Rule 6 packs stacked inputs after the first in a grid row a microgrid apart.
		if (IsStackedInputSource(*Node))
		{
			Test.TestEqual(
				*FString::Printf(TEXT("%s: every moved input '%s' starts on a microgrid X rule"), *Context, *Node->GetName()),
				Node->NodePosX % MicrogridSize,
				0
			);
			continue;
		}
		Test.TestEqual(
			*FString::Printf(
				TEXT("%s: every moved node '%s' starts on a visible major-grid X rule"), *Context, *Node->GetName()
			),
			Node->NodePosX % MajorGridSize,
			0
		);
	}
}

/**
 * Document rules checked on the output itself (Docs/FORMATTING_STYLES.md), next to the comparison
 * with the authored graph (owner, 2026-11-29: both). W1 applies to the drawn wire only when
 * routing is on; with routing off a wire past intermediate nodes is accepted.
 */
void VerifyDocumentRules(
	FAutomationTestBase& Test,
	const FString& Context,
	const TCHAR* Stage,
	const FGraphQualityMetrics& After,
	const FK2FormatResult& Result,
	const bool bRouted
)
{
	Test.TestEqual(*FString::Printf(TEXT("%s: %s G1 no node overlaps"), *Context, Stage), After.NodeOverlapCount, 0);
	Test.TestEqual(
		*FString::Printf(TEXT("%s: %s G2 one cell between horizontal neighbours"), *Context, Stage),
		After.InsufficientHorizontalNodeGapCount,
		0
	);
	Test.TestEqual(
		*FString::Printf(TEXT("%s: %s F1 primary execution wires are straight"), *Context, Stage),
		After.NonStraightPreferredExecutionEdgeCount,
		0
	);
	if (bRouted)
	{
		Test.TestEqual(
			*FString::Printf(TEXT("%s: %s W1 no drawn wire passes under a node"), *Context, Stage),
			After.WireThroughNodeCount,
			0
		);
		for (const FString& Wire : After.WiresThroughNodes)
		{
			Test.AddInfo(FString::Printf(TEXT("%s %s W1: %s"), *Context, Stage, *Wire));
		}
	}
	TArray<FString> CommentReports;
	for (const FString& Line : Result.Diagnostics)
	{
		if (Line.StartsWith(TEXT("C1:"))) { CommentReports.Add(Line); }
	}
	Test.TestEqual(
		*FString::Printf(TEXT("%s: %s C1 every comment wraps only its members"), *Context, Stage), CommentReports.Num(), 0
	);
	for (const FString& Line : CommentReports)
	{
		Test.AddInfo(FString::Printf(TEXT("%s %s %s"), *Context, Stage, *Line));
	}
}

void VerifyRoutedReadabilityDoesNotRegress(
	FAutomationTestBase& Test, const FString& Context, const FGraphQualityMetrics& Before, const FGraphQualityMetrics& After
)
{
	Test.TestTrue(
		*FString::Printf(TEXT("%s: routed layout does not increase node overlaps"), *Context),
		After.NodeOverlapCount <= Before.NodeOverlapCount
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: routed sub-cell horizontal semantic-node gaps do not increase"), *Context),
		After.InsufficientHorizontalNodeGapCount <= Before.InsufficientHorizontalNodeGapCount
	);
	VerifyCrossingsArePaidFor(Test, Context, TEXT("routed"), Before, After);
	const int32 AllowedBackwardDataIncrease = FMath::Max(1, Before.BackwardDataEdgeCount / 4);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: routed layout does not materially increase backward data edges"), *Context),
		After.BackwardDataEdgeCount <= Before.BackwardDataEdgeCount + AllowedBackwardDataIncrease
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: routed layout does not materially increase backward data distance"), *Context),
		After.BackwardDataDistance <= Before.BackwardDataDistance * 1.25 + LayoutCellSize * 2.0 + GeometryEpsilon
	);

	Test.TestTrue(
		*FString::Printf(TEXT("%s: routed layout does not increase wires under nodes"), *Context),
		After.WireThroughNodeCount <= Before.WireThroughNodeCount
	);
	if (After.WireThroughNodeCount > Before.WireThroughNodeCount)
	{
		for (const FString& WireThroughNode : After.WiresThroughNodes)
		{
			Test.AddInfo(FString::Printf(TEXT("%s routed wire-under-node after format: %s"), *Context, *WireThroughNode));
		}
	}
}
} // namespace

IMPLEMENT_COMPLEX_AUTOMATION_TEST(
	FK2BlueprintCorpusModesTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.BlueprintModes",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

void FK2BlueprintCorpusModesTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const FBlueprintCorpusEntry& Entry : BlueprintCorpus)
	{
		OutBeautifiedNames.Add(FString(TEXT("Preserve.")) + Entry.Label);
		OutTestCommands.Add(FString(TEXT("Preserve|")) + Entry.ObjectPath);
		OutBeautifiedNames.Add(FString(TEXT("Canonical.")) + Entry.Label);
		OutTestCommands.Add(FString(TEXT("Canonical|")) + Entry.ObjectPath);
	}
}

bool FK2BlueprintCorpusModesTest::RunTest(const FString& Parameters)
{
	FString Mode;
	FString ObjectPath;
	if (!Parameters.Split(TEXT("|"), &Mode, &ObjectPath)
		|| (!Mode.Equals(TEXT("Preserve")) && !Mode.Equals(TEXT("Canonical"))))
	{
		AddError(FString::Printf(TEXT("Invalid Blueprint corpus command '%s'."), *Parameters));
		return false;
	}
	const bool bCanonicalReflow = Mode.Equals(TEXT("Canonical"));
	const FBlueprintCorpusEntry* Entry = nullptr;
	for (const FBlueprintCorpusEntry& Candidate : BlueprintCorpus)
	{
		if (ObjectPath == Candidate.ObjectPath)
		{
			Entry = &Candidate;
			break;
		}
	}
	if (Entry == nullptr)
	{
		AddError(FString::Printf(TEXT("Unknown Blueprint corpus object path '%s'."), *ObjectPath));
		return false;
	}
	UBlueprint* SourceBlueprint = LoadObject<UBlueprint>(nullptr, Entry->ObjectPath);
	if (SourceBlueprint == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load corpus Blueprint '%s'."), Entry->ObjectPath));
		return false;
	}
	AddInfo(
		FString::Printf(
			TEXT("Corpus mode=%s; selection evidence: %s"),
			bCanonicalReflow ? TEXT("CanonicalReflow") : TEXT("PreserveHumanLayout"),
			Entry->SelectionEvidence
		)
	);

	TArray<UEdGraph*> SourceGraphs;
	SourceBlueprint->GetAllGraphs(SourceGraphs);
	SourceGraphs.Sort([](const UEdGraph& Left, const UEdGraph& Right)
					  { return Left.GetPathName() < Right.GetPathName(); });
	TMap<const UEdGraph*, FString> SourceStateBefore;
	for (const UEdGraph* SourceGraph : SourceGraphs)
	{
		if (SourceGraph != nullptr) { SourceStateBefore.Add(SourceGraph, CaptureGraphState(*SourceGraph)); }
	}
	UPackage* SourcePackage = SourceBlueprint->GetOutermost();
	const bool bSourcePackageWasDirty = SourcePackage != nullptr && SourcePackage->IsDirty();
	UBlueprint* WorkingBlueprint = DuplicateBlueprintKeepingName(*SourceBlueprint, TEXT("Corpus"));
	UBlueprint* RoutedBlueprint = DuplicateBlueprintKeepingName(*SourceBlueprint, TEXT("CorpusRouted"));
	if (WorkingBlueprint == nullptr || RoutedBlueprint == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not create transient Blueprint copies for '%s'."), Entry->ObjectPath));
		return false;
	}

	UFormatterSettings* Settings = MakeCorpusSettings(bCanonicalReflow);
	int32 TestedGraphCount = 0;
	int32 TestedNodeCount = 0;

	for (UEdGraph* SourceGraph : SourceGraphs)
	{
		if (SourceGraph == nullptr || FBlueprintEditorUtils::IsGraphIntermediate(SourceGraph)
			|| SourceGraph->GetName().EndsWith(TEXT("_MERGED")))
		{
			continue;
		}

		UEdGraph* WorkingGraph = FindDuplicatedGraph(*WorkingBlueprint, *SourceGraph);
		if (WorkingGraph == nullptr)
		{
			AddError(
				FString::Printf(
					TEXT("%s: failed to find the graph in its transient Blueprint copy."), *SourceGraph->GetPathName()
				)
			);
			continue;
		}

		TSet<UEdGraphNode*> Scope;
		int32 RealNodeCount = 0;
		if (!BuildFormattingScope(*WorkingGraph, Scope, RealNodeCount)) { continue; }
		++TestedGraphCount;
		TestedNodeCount += RealNodeCount;
		const FString Context = Mode + TEXT(".") + SourceBlueprint->GetName() + TEXT(".") + SourceGraph->GetName();

		const FGraphGeometrySnapshot OracleGeometry = MeasureCorpusGeometry(*WorkingGraph);
		const FScopedOracleGeometry Oracle(OracleGeometry);
		const TArray<FString> TopologyBefore = CaptureTopology(*WorkingGraph);
		const int32 GraphNodeCountBefore = WorkingGraph->Nodes.Num();
		const FGraphQualityMetrics QualityBefore = MeasureQuality(*WorkingGraph);
		const FString DumpName = Mode + TEXT("__") + SourceBlueprint->GetName() + TEXT("__") + SourceGraph->GetName();
		FCorpusDump Dump(*WorkingGraph, OracleGeometry, DumpName);
		const FK2FormatResult FirstResult =
			FK2GraphFormatter::Format(*WorkingGraph, OracleGeometry, Scope, false, *Settings);
		Dump.Add(TEXT("after"), TEXT("result"), *WorkingGraph, FirstResult);
		const bool bResourceCarrierDetachGraph =
			FCString::Strcmp(Entry->ObjectPath, TEXT("/Game/Player/HeldObject/BPC_ResourceCarrier.BPC_ResourceCarrier")) == 0
			&& SourceGraph->GetName() == TEXT("DetachActor");
		const bool bRequiredFormattedGraph =
			(Entry->RequiredFormattedGraph != nullptr && SourceGraph->GetName() == Entry->RequiredFormattedGraph)
			|| bResourceCarrierDetachGraph;
		if (bRequiredFormattedGraph)
		{
			if (FirstResult.bSafetyRejected)
			{
				AddInfo(FString::Printf(TEXT("%s targeted rejection: %s"), *Context, *DescribeResult(FirstResult)));
			}
			TestFalse(
				*FString::Printf(TEXT("%s: the targeted repro is not discarded by the readability safety gate"), *Context),
				FirstResult.bSafetyRejected
			);
			TestEqual(
				*FString::Printf(TEXT("%s: the targeted repro produces a formatted layout"), *Context),
				FirstResult.Status,
				EK2FormatStatus::Formatted
			);
			TestTrue(
				*FString::Printf(TEXT("%s: the targeted repro performs useful node movement"), *Context),
				FirstResult.MovedNodeCount > 0
			);
		}
		TestTrue(
			*FString::Printf(TEXT("%s: formatter completes or safely keeps the authored layout"), *Context),
			IsSuccessfulFormatStatus(FirstResult.Status)
		);
		if (!IsSuccessfulFormatStatus(FirstResult.Status))
		{
			AddError(FString::Printf(TEXT("%s: %s"), *Context, *DescribeResult(FirstResult)));
			continue;
		}

		const FGraphQualityMetrics QualityAfter = MeasureQuality(*WorkingGraph);
		TestEqual(
			*FString::Printf(TEXT("%s: formatting without routing preserves the physical node count"), *Context),
			WorkingGraph->Nodes.Num(),
			GraphNodeCountBefore
		);
		TestTrue(
			*FString::Printf(TEXT("%s: formatting without routing preserves every logical pin link"), *Context),
			CaptureTopology(*WorkingGraph) == TopologyBefore
		);
		if (!bCanonicalReflow) { VerifyRootPreservation(*this, Context, QualityBefore, QualityAfter); }
		VerifyReadabilityDoesNotRegress(
			*this, Context, QualityBefore, QualityAfter, !bCanonicalReflow && IsTidyFromDocumentEnabled()
		);
		if (bCanonicalReflow)
		{
			VerifyDocumentRules(*this, Context, TEXT("formatted"), QualityAfter, FirstResult, false);
		}
		if (!bCanonicalReflow) { VerifyTidyMovement(*this, Context, QualityBefore, QualityAfter); }
		VerifyFormattedSemanticNodeXGrid(*this, Context, *WorkingGraph, QualityBefore, FirstResult);
		if (bResourceCarrierDetachGraph)
		{
			for (const FString& Gap : QualityAfter.InsufficientHorizontalNodeGaps)
			{
				AddInfo(FString::Printf(TEXT("%s insufficient horizontal node gap: %s"), *Context, *Gap));
			}
			for (const FString& Gap : QualityAfter.InsufficientStraightExecutionGaps)
			{
				AddInfo(FString::Printf(TEXT("%s insufficient execution gap: %s"), *Context, *Gap));
			}
			if (QualityAfter.InsufficientStraightExecutionGapCount > 0)
			{
				TArray<FString> NodePositions;
				for (const TObjectPtr<UEdGraphNode>& NodePointer : WorkingGraph->Nodes)
				{
					const UEdGraphNode* Node = NodePointer.Get();
					if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>()) { continue; }
					const FVector2D Size = ResolveNodeSize(*Node);
					NodePositions.Add(
						FString::Printf(
							TEXT("%s=(%d,%d;%.0fx%.0f)"), *Node->GetName(), Node->NodePosX, Node->NodePosY, Size.X, Size.Y
						)
					);
				}
				NodePositions.Sort();
				AddInfo(
					FString::Printf(
						TEXT("%s first-pass node positions: %s"), *Context, *FString::Join(NodePositions, TEXT(", "))
					)
				);
			}
			TestEqual(
				*FString::Printf(TEXT("%s: every straight execution edge retains one full major-grid gutter"), *Context),
				QualityAfter.InsufficientStraightExecutionGapCount,
				0
			);
			TestEqual(
				*FString::Printf(TEXT("%s: horizontally adjacent semantic nodes retain one full major-grid gutter"), *Context),
				QualityAfter.InsufficientHorizontalNodeGapCount,
				0
			);
			VerifyResourceCarrierDetachRerouteColumns(*this, Context, *WorkingGraph, FirstResult);
		}

		const FK2FormatResult SecondResult =
			FK2GraphFormatter::Format(*WorkingGraph, MeasureCorpusGeometry(*WorkingGraph), Scope, false, *Settings);
		Dump.Add(TEXT("second"), TEXT("second_pass"), *WorkingGraph, SecondResult);
		if (SecondResult.MovedNodeCount > 0)
		{
			TArray<FString> SecondPassMoves;
			for (const TPair<const UEdGraphNode*, FVector2D>& BeforePosition : QualityAfter.Positions)
			{
				const UEdGraphNode* Node = BeforePosition.Key;
				const FVector2D AfterPosition(Node->NodePosX, Node->NodePosY);
				if (!AfterPosition.Equals(BeforePosition.Value, GeometryEpsilon))
				{
					SecondPassMoves.Add(
						FString::Printf(
							TEXT("%s (%.0f,%.0f)->(%.0f,%.0f)"),
							*Node->GetName(),
							BeforePosition.Value.X,
							BeforePosition.Value.Y,
							AfterPosition.X,
							AfterPosition.Y
						)
					);
				}
			}
			SecondPassMoves.Sort();
			TArray<FString> FirstPassPositions;
			for (const TPair<const UEdGraphNode*, FVector2D>& Position : QualityAfter.Positions)
			{
				if (Position.Key != nullptr)
				{
					FirstPassPositions.Add(
						FString::Printf(
							TEXT("%s=(%.0f,%.0f)"), *Position.Key->GetName(), Position.Value.X, Position.Value.Y
						)
					);
				}
			}
			FirstPassPositions.Sort();
			AddInfo(
				FString::Printf(
					TEXT("%s non-idempotent second pass: %s; first-pass positions: %s; first pass: %s; second pass: %s"),
					*Context,
					*FString::Join(SecondPassMoves, TEXT(", ")),
					*FString::Join(FirstPassPositions, TEXT(", ")),
					*DescribeResult(FirstResult),
					*DescribeResult(SecondResult)
				)
			);
		}
		TestTrue(
			*FString::Printf(TEXT("%s: the idempotence pass completes safely"), *Context),
			IsSuccessfulFormatStatus(SecondResult.Status)
		);
		TestEqual(*FString::Printf(TEXT("%s: the second pass moves no nodes"), *Context), SecondResult.MovedNodeCount, 0);
		TestEqual(
			*FString::Printf(TEXT("%s: the second pass resizes no comments"), *Context), SecondResult.ResizedCommentCount, 0
		);
		TestTrue(
			*FString::Printf(TEXT("%s: the idempotence pass preserves every logical pin link"), *Context),
			CaptureTopology(*WorkingGraph) == TopologyBefore
		);

		AddInfo(
			FString::Printf(
				TEXT(
					"%s: nodes=%d moved=%d overlaps=%d->%d preferred-bends=%d->%d exec-crossings=%d->%d "
					"data-crossings=%d->%d wire-under-node=%d->%d result='%s'"
				),
				*Context,
				RealNodeCount,
				FirstResult.MovedNodeCount,
				QualityBefore.NodeOverlapCount,
				QualityAfter.NodeOverlapCount,
				QualityBefore.NonStraightPreferredExecutionEdgeCount,
				QualityAfter.NonStraightPreferredExecutionEdgeCount,
				QualityBefore.ExecutionCrossingCount,
				QualityAfter.ExecutionCrossingCount,
				QualityBefore.DataCrossingCount,
				QualityAfter.DataCrossingCount,
				QualityBefore.WireThroughNodeCount,
				QualityAfter.WireThroughNodeCount,
				*DescribeResult(FirstResult)
			)
		);

		UEdGraph* RoutedGraph = FindDuplicatedGraph(*RoutedBlueprint, *SourceGraph);
		if (RoutedGraph == nullptr)
		{
			AddError(FString::Printf(TEXT("%s: failed to find the graph in its routed Blueprint copy."), *Context));
			continue;
		}
		TSet<UEdGraphNode*> RoutedScope;
		int32 RoutedRealNodeCount = 0;
		if (!BuildFormattingScope(*RoutedGraph, RoutedScope, RoutedRealNodeCount))
		{
			AddError(FString::Printf(TEXT("%s: routed duplicate unexpectedly became unsupported."), *Context));
			continue;
		}
		TestEqual(
			*FString::Printf(TEXT("%s: routed duplicate starts with every real K2 node"), *Context), RoutedRealNodeCount, RealNodeCount
		);

		const FGraphGeometrySnapshot RoutedOracleGeometry = MeasureCorpusGeometry(*RoutedGraph);
		const FScopedOracleGeometry RoutedOracle(RoutedOracleGeometry);
		const TArray<FString> LogicalTopologyBefore = CaptureLogicalTopology(*RoutedGraph);
		const int32 AuthoredNodeCountBefore = CountAuthoredNodes(*RoutedGraph);
		const FGraphQualityMetrics RoutedQualityBefore = MeasureQuality(*RoutedGraph);
		FCorpusDump RoutedDump(*RoutedGraph, RoutedOracleGeometry, DumpName + TEXT("__routed"));
		const FK2FormatResult RoutedResult =
			FK2GraphFormatter::Format(*RoutedGraph, RoutedOracleGeometry, RoutedScope, true, *Settings);
		RoutedDump.Add(TEXT("after"), TEXT("result"), *RoutedGraph, RoutedResult);
		TestTrue(
			*FString::Printf(TEXT("%s: format-and-route completes or safely keeps the authored layout"), *Context),
			IsSuccessfulFormatStatus(RoutedResult.Status)
		);
		if (!IsSuccessfulFormatStatus(RoutedResult.Status))
		{
			AddError(FString::Printf(TEXT("%s routed: %s"), *Context, *DescribeResult(RoutedResult)));
			continue;
		}

		const FGraphQualityMetrics RoutedQualityAfter = MeasureQuality(*RoutedGraph);
		TestEqual(
			*FString::Printf(TEXT("%s: routing preserves every authored node"), *Context),
			CountAuthoredNodes(*RoutedGraph),
			AuthoredNodeCountBefore
		);
		TestTrue(
			*FString::Printf(TEXT("%s: routing preserves logical endpoint topology"), *Context),
			CaptureLogicalTopology(*RoutedGraph) == LogicalTopologyBefore
		);
		if (!bCanonicalReflow)
		{
			VerifyRootPreservation(*this, Context + TEXT(" routed"), RoutedQualityBefore, RoutedQualityAfter);
		}
		VerifyRoutedReadabilityDoesNotRegress(*this, Context, RoutedQualityBefore, RoutedQualityAfter);
		if (bCanonicalReflow)
		{
			VerifyDocumentRules(*this, Context, TEXT("routed"), RoutedQualityAfter, RoutedResult, true);
		}
		if (!bCanonicalReflow)
		{
			VerifyTidyMovement(*this, Context + TEXT(" routed"), RoutedQualityBefore, RoutedQualityAfter);
		}
		if (bResourceCarrierDetachGraph)
		{
			for (const FString& Gap : RoutedQualityAfter.InsufficientHorizontalNodeGaps)
			{
				AddInfo(FString::Printf(TEXT("%s routed insufficient horizontal node gap: %s"), *Context, *Gap));
			}
			for (const FString& Gap : RoutedQualityAfter.InsufficientStraightExecutionGaps)
			{
				AddInfo(FString::Printf(TEXT("%s routed insufficient execution gap: %s"), *Context, *Gap));
			}
			TestEqual(
				*FString::Printf(TEXT("%s routed: every straight execution edge retains one full major-grid gutter"), *Context),
				RoutedQualityAfter.InsufficientStraightExecutionGapCount,
				0
			);
			TestEqual(
				*FString::Printf(
					TEXT("%s routed: horizontally adjacent semantic nodes retain one full major-grid gutter"), *Context
				),
				RoutedQualityAfter.InsufficientHorizontalNodeGapCount,
				0
			);
			VerifyResourceCarrierDetachRerouteColumns(*this, Context + TEXT(" routed"), *RoutedGraph, RoutedResult);
		}

		const int32 RoutedNodeCountAfterFirstPass = RoutedGraph->Nodes.Num();
		const FGraphQualityMetrics RoutedQualityBeforeSecondPass = MeasureQuality(*RoutedGraph);
		TSet<UEdGraphNode*> RoutedSecondPassScope;
		int32 RoutedSecondPassNodeCount = 0;
		if (!BuildFormattingScope(*RoutedGraph, RoutedSecondPassScope, RoutedSecondPassNodeCount))
		{
			AddError(FString::Printf(TEXT("%s: routed graph became unsupported before its idempotence pass."), *Context));
			continue;
		}
		const FK2FormatResult RoutedSecondResult = FK2GraphFormatter::Format(
			*RoutedGraph, MeasureCorpusGeometry(*RoutedGraph), RoutedSecondPassScope, true, *Settings
		);
		RoutedDump.Add(TEXT("second"), TEXT("second_pass"), *RoutedGraph, RoutedSecondResult);
		const FGraphQualityMetrics RoutedQualityAfterSecondPass = MeasureQuality(*RoutedGraph);
		if (RoutedSecondResult.MovedNodeCount > 0)
		{
			TArray<FString> SecondPassMoves;
			for (const TPair<const UEdGraphNode*, FVector2D>& BeforePosition : RoutedQualityBeforeSecondPass.Positions)
			{
				const UEdGraphNode* Node = BeforePosition.Key;
				const FVector2D* AfterPosition = RoutedQualityAfterSecondPass.Positions.Find(Node);
				if (Node != nullptr && AfterPosition != nullptr
					&& !AfterPosition->Equals(BeforePosition.Value, GeometryEpsilon))
				{
					SecondPassMoves.Add(
						FString::Printf(
							TEXT("%s (%.0f,%.0f)->(%.0f,%.0f)"),
							*Node->GetName(),
							BeforePosition.Value.X,
							BeforePosition.Value.Y,
							AfterPosition->X,
							AfterPosition->Y
						)
					);
				}
			}
			SecondPassMoves.Sort();
			AddInfo(
				FString::Printf(
					TEXT("%s routed non-idempotent second pass: %s; first pass: %s; second pass: %s"),
					*Context,
					*FString::Join(SecondPassMoves, TEXT(", ")),
					*DescribeResult(RoutedResult),
					*DescribeResult(RoutedSecondResult)
				)
			);
		}
		TestTrue(
			*FString::Printf(TEXT("%s: routed idempotence pass completes safely"), *Context),
			IsSuccessfulFormatStatus(RoutedSecondResult.Status)
		);
		TestEqual(
			*FString::Printf(TEXT("%s: routed second pass moves no nodes"), *Context), RoutedSecondResult.MovedNodeCount, 0
		);
		TestEqual(
			*FString::Printf(TEXT("%s: routed second pass creates no reroute nodes"), *Context),
			RoutedSecondResult.CreatedKnotCount,
			0
		);
		TestEqual(
			*FString::Printf(TEXT("%s: routed second pass keeps the node count stable"), *Context),
			RoutedGraph->Nodes.Num(),
			RoutedNodeCountAfterFirstPass
		);
		TestTrue(
			*FString::Printf(TEXT("%s: routed idempotence preserves logical endpoint topology"), *Context),
			CaptureLogicalTopology(*RoutedGraph) == LogicalTopologyBefore
		);
		if (!bCanonicalReflow)
		{
			VerifyTidyMovement(
				*this, Context + TEXT(" routed second pass"), RoutedQualityBeforeSecondPass, RoutedQualityAfterSecondPass
			);
		}
		AddInfo(
			FString::Printf(
				TEXT(
					"%s routed: moved=%d routed-wires=%d knots=%d overlaps=%d->%d exec-crossings=%d->%d "
					"wire-under-node=%d->%d result='%s'"
				),
				*Context,
				RoutedResult.MovedNodeCount,
				RoutedResult.RoutedWireCount,
				RoutedResult.CreatedKnotCount,
				RoutedQualityBefore.NodeOverlapCount,
				RoutedQualityAfter.NodeOverlapCount,
				RoutedQualityBefore.ExecutionCrossingCount,
				RoutedQualityAfter.ExecutionCrossingCount,
				RoutedQualityBefore.WireThroughNodeCount,
				RoutedQualityAfter.WireThroughNodeCount,
				*DescribeResult(RoutedResult)
			)
		);
	}

	TestTrue(TEXT("the corpus asset contains at least one eligible authored K2 graph"), TestedGraphCount > 0);
	TestTrue(TEXT("the corpus asset exercises at least two real K2 nodes"), TestedNodeCount >= 2);
	for (const TPair<const UEdGraph*, FString>& Pair : SourceStateBefore)
	{
		TestTrue(
			*FString::Printf(
				TEXT("%s: the loaded source graph's layout and topology remain unchanged"), *Pair.Key->GetPathName()
			),
			CaptureGraphState(*Pair.Key) == Pair.Value
		);
	}
	if (SourcePackage != nullptr)
	{
		TestEqual(
			TEXT("the source Blueprint package dirty flag is unchanged"), SourcePackage->IsDirty(), bSourcePackageWasDirty
		);
	}
	return true;
}

// Repro for the else-if chain bend (Docs/FORMATTING_STYLES.md, 2026-11-30): with every `then` arm above
// the spine, block ordering added crossings and the layout dropped all alignment blocks. Only the
// layout core reproduced it on this real graph; the exec-only fixtures stayed straight.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusElseIfChainStaysStraightTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.ElseIfChain.Lever3StaysStraight",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusElseIfChainStaysStraightTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TCHAR* ObjectPath =
		TEXT("/Game/Development/AnalogicInteractions/BP_GYM_AnalogicInteraction_Lever_3.BP_GYM_AnalogicInteraction_Lever_3");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, TEXT("ElseIfChain"));
	UEdGraph* SourceGraph = nullptr;
	for (UEdGraph* Graph : Source->UbergraphPages)
	{
		if (Graph != nullptr && Graph->GetName() == TEXT("EventGraph")) { SourceGraph = Graph; }
	}
	UEdGraph* Graph = Working != nullptr && SourceGraph != nullptr ? FindDuplicatedGraph(*Working, *SourceGraph) : nullptr;
	if (Graph == nullptr)
	{
		AddError(TEXT("Could not copy the EventGraph."));
		return false;
	}
	TSet<UEdGraphNode*> Scope;
	int32 RealNodeCount = 0;
	if (!TestTrue(TEXT("the graph has a formatting scope"), BuildFormattingScope(*Graph, Scope, RealNodeCount)))
	{
		return false;
	}
	UFormatterSettings* Settings = MakeCorpusSettings(true);
	const FK2FormatResult Result =
		FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, false, *Settings);
	TestTrue(TEXT("the graph formats"), Result.Status == EK2FormatStatus::Formatted);
	const FGraphGeometrySnapshot After = MeasureCorpusGeometry(*Graph);
	const auto PinY = [&After](const UEdGraphPin& Pin)
	{
		const FGraphPinGeometrySnapshot* Measured = After.FindPin(&Pin);
		return Measured != nullptr ? Pin.GetOwningNode()->NodePosY + Measured->NodeOffset.Y
								   : TNumericLimits<double>::Max();
	};
	int32 ChainLinks = 0;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
	{
		if (Node == nullptr || !Node->IsA<UK2Node_IfThenElse>()) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsSpineExecutionPin(*Pin)) { continue; }
			for (const UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (Linked == nullptr || !Linked->GetOwningNode()->IsA<UK2Node_IfThenElse>()) { continue; }
				++ChainLinks;
				TestTrue(
					*FString::Printf(
						TEXT("%s.%s -> %s is straight (%.0f vs %.0f)"),
						*Node->GetName(),
						*Pin->PinName.ToString(),
						*Linked->GetOwningNode()->GetName(),
						PinY(*Pin),
						PinY(*Linked)
					),
					FMath::IsNearlyEqual(PinY(*Pin), PinY(*Linked), GeometryEpsilon)
				);
			}
		}
	}
	TestTrue(TEXT("the graph has Branch-to-Branch spine links"), ChainLinks >= 4);
	return true;
}

// Reroutes whose centre is inside a comment box that holds none of their net's end nodes.
int32 CountForeignReroutes(const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry)
{
	const auto BoxOf = [&Geometry](const UEdGraphNode& Node)
	{
		const FGraphNodeGeometrySnapshot* Measured = Geometry.FindNode(&Node);
		const FVector2D Size = Measured != nullptr && Measured->HasBounds() ? FVector2D(Measured->Bounds->GetSize())
																			: FVector2D(42.0, 24.0);
		const FVector2D Min(Node.NodePosX, Node.NodePosY);
		return FBox2D(Min, Min + Size);
	};
	TArray<FBox2D> Comments;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node.Get()))
		{
			const FVector2D Min(Comment->NodePosX, Comment->NodePosY);
			Comments.Add(FBox2D(Min, Min + FVector2D(Comment->NodeWidth, Comment->NodeHeight)));
		}
	}
	int32 Foreign = 0;
	TSet<const UEdGraphNode*> Seen;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node == nullptr || !Node->IsA<UK2Node_Knot>() || Seen.Contains(Node.Get())) { continue; }
		TArray<const UEdGraphNode*> Stack{ Node.Get() };
		TArray<const UEdGraphNode*> Knots;
		TSet<const UEdGraphNode*> Ends;
		Seen.Add(Node.Get());
		while (!Stack.IsEmpty())
		{
			const UEdGraphNode* Current = Stack.Pop(EAllowShrinking::No);
			Knots.Add(Current);
			for (const UEdGraphPin* Pin : Current->Pins)
			{
				for (const UEdGraphPin* Linked : Pin != nullptr ? Pin->LinkedTo : TArray<UEdGraphPin*>())
				{
					const UEdGraphNode* Other = Linked != nullptr ? Linked->GetOwningNode() : nullptr;
					if (Other == nullptr) { continue; }
					if (!Other->IsA<UK2Node_Knot>()) { Ends.Add(Other); }
					else if (!Seen.Contains(Other))
					{
						Seen.Add(Other);
						Stack.Add(Other);
					}
				}
			}
		}
		for (const UEdGraphNode* Knot : Knots)
		{
			const FVector2D Centre = BoxOf(*Knot).GetCenter();
			for (const FBox2D& Comment : Comments)
			{
				const bool bHoldsEnd =
					Algo::AnyOf(Ends, [&](const UEdGraphNode* End) { return Comment.IsInside(BoxOf(*End)); });
				Foreign += Comment.IsInside(Centre) && !bHoldsEnd ? 1 : 0;
			}
		}
	}
	return Foreign;
}

// Owner rule (2026-12-02, option 1): a reroute sits in the comment box of its wire's ends. In
// BP_TheLight a three-reroute net feeding Target pins found its first free lane 2,300 units above its
// section, and the comment split then boxed the reroutes alone (Docs/FORMATTING_STYLES.md).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusRerouteStaysInCommentTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.RerouteStaysInComment.TheLight",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusRerouteStaysInCommentTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Rule =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.RerouteStaysInComment"));
	if (!TestNotNull(TEXT("the rule switch exists"), Rule)) { return false; }
	const int32 Previous = Rule->GetInt();
	ON_SCOPE_EXIT { Rule->Set(Previous, ECVF_SetByCode); };
	// The split rule also removes the reroute-only box this defect produced; keep it off to test this rule alone.
	IConsoleVariable* SplitRule =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.SplitDropsRerouteOnlyPieces"));
	if (!TestNotNull(TEXT("the split rule switch exists"), SplitRule)) { return false; }
	const int32 PreviousSplit = SplitRule->GetInt();
	ON_SCOPE_EXIT { SplitRule->Set(PreviousSplit, ECVF_SetByCode); };
	SplitRule->Set(0, ECVF_SetByCode);

	const TCHAR* ObjectPath = TEXT("/Game/Blueprints/CommandChair/BP_TheLight.BP_TheLight");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	UEdGraph* SourceGraph = nullptr;
	for (UEdGraph* Graph : Source->UbergraphPages)
	{
		if (Graph != nullptr && Graph->GetName() == TEXT("EventGraph")) { SourceGraph = Graph; }
	}
	if (!TestNotNull(TEXT("the EventGraph exists"), SourceGraph)) { return false; }

	const auto FormatCopy = [&](const int32 RuleValue, const TCHAR* Label, int32& OutForeign, bool& bOutStable)
	{
		Rule->Set(RuleValue, ECVF_SetByCode);
		UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, Label);
		UEdGraph* Graph = Working != nullptr ? FindDuplicatedGraph(*Working, *SourceGraph) : nullptr;
		TSet<UEdGraphNode*> Scope;
		int32 RealNodeCount = 0;
		if (Graph == nullptr || !BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		UFormatterSettings* Settings = MakeCorpusSettings(true);
		const FK2FormatResult First =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		if (First.Status != EK2FormatStatus::Formatted) { return false; }
		OutForeign = CountForeignReroutes(*Graph, MeasureCorpusGeometry(*Graph));
		TMap<FString, FIntPoint> Positions;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
		{
			if (Node != nullptr) { Positions.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY)); }
		}
		Scope.Reset();
		if (!BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		const FK2FormatResult Second =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		bOutStable = Second.Status == EK2FormatStatus::Formatted || Second.Status == EK2FormatStatus::NoChanges;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
		{
			const FIntPoint* Before = Node != nullptr ? Positions.Find(Node->GetName()) : nullptr;
			bOutStable &= Before != nullptr && *Before == FIntPoint(Node->NodePosX, Node->NodePosY);
		}
		return true;
	};

	int32 ForeignOff = 0;
	int32 ForeignOn = 0;
	bool bStableOff = false;
	bool bStableOn = false;
	if (!TestTrue(TEXT("the graph formats with the rule off"), FormatCopy(0, TEXT("RerouteRuleOff"), ForeignOff, bStableOff)))
	{
		return false;
	}
	if (!TestTrue(TEXT("the graph formats with the rule on"), FormatCopy(1, TEXT("RerouteRuleOn"), ForeignOn, bStableOn)))
	{
		return false;
	}
	AddInfo(
		FString::Printf(TEXT("reroutes in a box holding none of their ends: rule off %d, rule on %d"), ForeignOff, ForeignOn)
	);
	TestTrue(TEXT("with the rule off the defect reproduces"), ForeignOff > 0);
	TestEqual(TEXT("with the rule on no reroute sits in a box holding none of its ends"), ForeignOn, 0);
	TestTrue(TEXT("with the rule on press two changes nothing"), bStableOn);
	return true;
}

// Owner rule (2026-12-03): the comment split does not box reroutes alone. In VM_Ship_Data.VisitFeature
// an authored reroute in Comment_0 moved next to its other wire end, and the split made a new comment
// holding only that reroute (Docs/FORMATTING_STYLES.md).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusSplitDropsRerouteOnlyPiecesTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.SplitDropsRerouteOnlyPieces.VisitFeature",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusSplitDropsRerouteOnlyPiecesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Rule =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.SplitDropsRerouteOnlyPieces"));
	if (!TestNotNull(TEXT("the rule switch exists"), Rule)) { return false; }
	const int32 Previous = Rule->GetInt();
	ON_SCOPE_EXIT { Rule->Set(Previous, ECVF_SetByCode); };

	const TCHAR* ObjectPath = TEXT("/Game/Features/Assessment/Model/VM_Ship_Data.VM_Ship_Data");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	UEdGraph* SourceGraph = nullptr;
	for (UEdGraph* Graph : Source->FunctionGraphs)
	{
		if (Graph != nullptr && Graph->GetName() == TEXT("VisitFeature")) { SourceGraph = Graph; }
	}
	if (!TestNotNull(TEXT("the VisitFeature graph exists"), SourceGraph)) { return false; }

	const auto Snapshot = [](const UEdGraph& Graph)
	{
		TMap<FString, FIntRect> Boxes;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			if (Node == nullptr) { continue; }
			const FIntPoint Min(Node->NodePosX, Node->NodePosY);
			const FIntPoint Size = Node->IsA<UEdGraphNode_Comment>() ? FIntPoint(Node->NodeWidth, Node->NodeHeight)
																	 : FIntPoint::ZeroValue;
			Boxes.Add(Node->GetName(), FIntRect(Min, Min + Size));
		}
		return Boxes;
	};
	const auto FormatCopy = [&](const int32 RuleValue, const TCHAR* Label, int32& OutForeign, bool& bOutStable)
	{
		Rule->Set(RuleValue, ECVF_SetByCode);
		UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, Label);
		UEdGraph* Graph = Working != nullptr ? FindDuplicatedGraph(*Working, *SourceGraph) : nullptr;
		TSet<UEdGraphNode*> Scope;
		int32 RealNodeCount = 0;
		if (Graph == nullptr || !BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		UFormatterSettings* Settings = MakeCorpusSettings(true);
		const FK2FormatResult First =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		if (First.Status != EK2FormatStatus::Formatted) { return false; }
		OutForeign = CountForeignReroutes(*Graph, MeasureCorpusGeometry(*Graph));
		const TMap<FString, FIntRect> AfterFirst = Snapshot(*Graph);
		Scope.Reset();
		if (!BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		const FK2FormatResult Second =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		bOutStable = Second.Status == EK2FormatStatus::NoChanges
				  && Snapshot(*Graph).OrderIndependentCompareEqual(AfterFirst);
		if (!bOutStable) { AddInfo(FString::Printf(TEXT("press two (rule %d): %s"), RuleValue, *Second.Message)); }
		return true;
	};

	int32 ForeignOff = 0;
	int32 ForeignOn = 0;
	bool bStableOff = false;
	bool bStableOn = false;
	if (!TestTrue(TEXT("the graph formats with the rule off"), FormatCopy(0, TEXT("SplitRuleOff"), ForeignOff, bStableOff)))
	{
		return false;
	}
	if (!TestTrue(TEXT("the graph formats with the rule on"), FormatCopy(1, TEXT("SplitRuleOn"), ForeignOn, bStableOn)))
	{
		return false;
	}
	AddInfo(
		FString::Printf(TEXT("reroutes in a box holding none of their ends: rule off %d, rule on %d"), ForeignOff, ForeignOn)
	);
	TestTrue(TEXT("with the rule off the defect reproduces"), ForeignOff > 0);
	TestEqual(TEXT("with the rule on no reroute sits in a box holding none of its ends"), ForeignOn, 0);
	TestTrue(TEXT("with the rule on press two changes no node and no comment box"), bStableOn);
	return true;
}

// Experiment (2026-12-04, PROPOSED): an execution cycle is ranked left to right from its entry. In
// STT_LookAtLocation the six-node retry loop shared one column, so five exec links ran back into it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusRankLoopBodiesTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.RankLoopBodies.LookAtLocation",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusRankLoopBodiesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Rule = IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.RankLoopBodies"));
	if (!TestNotNull(TEXT("the rule switch exists"), Rule)) { return false; }
	const int32 Previous = Rule->GetInt();
	ON_SCOPE_EXIT { Rule->Set(Previous, ECVF_SetByCode); };

	const TCHAR* ObjectPath = TEXT("/Game/Blueprints/LightSatPawn/AI/STT_LookAtLocation.STT_LookAtLocation");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	UEdGraph* SourceGraph = nullptr;
	for (UEdGraph* Graph : Source->UbergraphPages)
	{
		if (Graph != nullptr && Graph->GetName() == TEXT("EventGraph")) { SourceGraph = Graph; }
	}
	if (!TestNotNull(TEXT("the EventGraph exists"), SourceGraph)) { return false; }

	// Exec links between semantic nodes, through reroutes, whose reader does not start right of the source.
	const auto CountNotForward = [](const UEdGraph& Graph)
	{
		int32 Count = 0;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
			for (const UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
				{
					continue;
				}
				TArray<const UEdGraphPin*> Pending(Pin->LinkedTo);
				TSet<const UEdGraphNode*> Seen;
				while (!Pending.IsEmpty())
				{
					const UEdGraphPin* Linked = Pending.Pop(EAllowShrinking::No);
					const UEdGraphNode* Target = Linked != nullptr ? Linked->GetOwningNode() : nullptr;
					if (Target == nullptr || Seen.Contains(Target)) { continue; }
					Seen.Add(Target);
					if (Target->IsA<UK2Node_Knot>())
					{
						for (const UEdGraphPin* KnotPin : Target->Pins)
						{
							if (KnotPin != nullptr && KnotPin->Direction == EGPD_Output)
							{
								Pending.Append(KnotPin->LinkedTo);
							}
						}
						continue;
					}
					Count += Target->NodePosX <= Node->NodePosX ? 1 : 0;
				}
			}
		}
		return Count;
	};
	const auto Positions = [](const UEdGraph& Graph)
	{
		TMap<FString, FIntPoint> Result;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			if (Node != nullptr) { Result.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY)); }
		}
		return Result;
	};
	const auto FormatCopy = [&](const int32 RuleValue, const TCHAR* Label, int32& OutNotForward, bool& bOutStable)
	{
		Rule->Set(RuleValue, ECVF_SetByCode);
		UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, Label);
		UEdGraph* Graph = Working != nullptr ? FindDuplicatedGraph(*Working, *SourceGraph) : nullptr;
		TSet<UEdGraphNode*> Scope;
		int32 RealNodeCount = 0;
		if (Graph == nullptr || !BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		UFormatterSettings* Settings = MakeCorpusSettings(true);
		const FK2FormatResult First =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		if (First.Status != EK2FormatStatus::Formatted) { return false; }
		OutNotForward = CountNotForward(*Graph);
		const TMap<FString, FIntPoint> AfterFirst = Positions(*Graph);
		Scope.Reset();
		if (!BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		const FK2FormatResult Second =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		bOutStable = Second.Status == EK2FormatStatus::NoChanges
				  && Positions(*Graph).OrderIndependentCompareEqual(AfterFirst);
		if (!bOutStable) { AddInfo(FString::Printf(TEXT("press two (rule %d): %s"), RuleValue, *Second.Message)); }
		return true;
	};

	int32 NotForwardOff = 0;
	int32 NotForwardOn = 0;
	bool bStableOff = false;
	bool bStableOn = false;
	if (!TestTrue(TEXT("the graph formats with the rule off"), FormatCopy(0, TEXT("LoopRuleOff"), NotForwardOff, bStableOff)))
	{
		return false;
	}
	if (!TestTrue(TEXT("the graph formats with the rule on"), FormatCopy(1, TEXT("LoopRuleOn"), NotForwardOn, bStableOn)))
	{
		return false;
	}
	AddInfo(FString::Printf(TEXT("exec links not pointing right: rule off %d, rule on %d"), NotForwardOff, NotForwardOn));
	TestTrue(TEXT("with the rule off the loop shares one column"), NotForwardOff > 1);
	TestEqual(TEXT("with the rule on only the loop-closing link points back"), NotForwardOn, 1);
	TestTrue(TEXT("with the rule on press two moves nothing"), bStableOn);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusDeepInputsGrowLeftTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.DeepInputsGrowLeft.ConvertMeshToTriangles",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusDeepInputsGrowLeftTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Rule =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.DeepInputsGrowLeft"));
	if (!TestNotNull(TEXT("the rule switch exists"), Rule)) { return false; }
	const int32 Previous = Rule->GetInt();
	ON_SCOPE_EXIT { Rule->Set(Previous, ECVF_SetByCode); };

	const TCHAR* ObjectPath =
		TEXT("/Game/Blueprints/CommandChair/Triangulator/BP_Triangulator_ToolMode.BP_Triangulator_ToolMode");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	UEdGraph* SourceGraph = nullptr;
	for (UEdGraph* Graph : Source->FunctionGraphs)
	{
		if (Graph != nullptr && Graph->GetName() == TEXT("ConvertMeshToTriangles")) { SourceGraph = Graph; }
	}
	if (!TestNotNull(TEXT("the ConvertMeshToTriangles graph exists"), SourceGraph)) { return false; }

	const auto WidthOf = [](const FGraphGeometrySnapshot& Geometry, const UEdGraphNode& Node)
	{
		const FGraphNodeGeometrySnapshot* Measured = Geometry.FindNode(&Node);
		return Measured != nullptr && Measured->HasBounds() ? FVector2D(Measured->Bounds->GetSize())
															: FVector2D::ZeroVector;
	};
	// Data links from one pure node into another whose source does not end left of the reader's start.
	const auto CountNotForward = [&WidthOf](const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry)
	{
		int32 Count = 0;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			const UK2Node* Pure = Cast<UK2Node>(Node.Get());
			if (Pure == nullptr || !Pure->IsNodePure()) { continue; }
			const double Right = Pure->NodePosX + WidthOf(Geometry, *Pure).X;
			for (const UEdGraphPin* Pin : Pure->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					const UK2Node* Reader = Linked != nullptr ? Cast<UK2Node>(Linked->GetOwningNode()) : nullptr;
					if (Reader == nullptr || !Reader->IsNodePure()) { continue; }
					Count += Right > Reader->NodePosX ? 1 : 0;
				}
			}
		}
		return Count;
	};
	const auto CountOverlaps = [&WidthOf](const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry)
	{
		TArray<FBox2D> Boxes;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
			const FVector2D Size = WidthOf(Geometry, *Node);
			if (Size.IsNearlyZero()) { continue; }
			const FVector2D Min(Node->NodePosX, Node->NodePosY);
			Boxes.Add(FBox2D(Min + FVector2D(1.0, 1.0), Min + Size - FVector2D(1.0, 1.0)));
		}
		int32 Count = 0;
		for (int32 A = 0; A < Boxes.Num(); ++A)
		{
			for (int32 B = A + 1; B < Boxes.Num(); ++B)
			{
				Count += Boxes[A].Intersect(Boxes[B]) ? 1 : 0;
			}
		}
		return Count;
	};
	const auto Positions = [](const UEdGraph& Graph)
	{
		TMap<FString, FIntPoint> Result;
		for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
		{
			if (Node != nullptr) { Result.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY)); }
		}
		return Result;
	};
	struct FOutcome
	{
		int32 NotForward = 0;
		int32 Overlaps = 0;
		bool bStable = false;
	};
	const auto FormatCopy = [&](const int32 RuleValue, const TCHAR* Label, FOutcome& Out)
	{
		Rule->Set(RuleValue, ECVF_SetByCode);
		UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, Label);
		UEdGraph* Graph = Working != nullptr ? FindDuplicatedGraph(*Working, *SourceGraph) : nullptr;
		TSet<UEdGraphNode*> Scope;
		int32 RealNodeCount = 0;
		if (Graph == nullptr || !BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		UFormatterSettings* Settings = MakeCorpusSettings(true);
		const FK2FormatResult First =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		if (First.Status != EK2FormatStatus::Formatted) { return false; }
		const FGraphGeometrySnapshot After = MeasureCorpusGeometry(*Graph);
		Out.NotForward = CountNotForward(*Graph, After);
		Out.Overlaps = CountOverlaps(*Graph, After);
		const TMap<FString, FIntPoint> AfterFirst = Positions(*Graph);
		Scope.Reset();
		if (!BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return false; }
		const FK2FormatResult Second =
			FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
		Out.bStable = Second.Status == EK2FormatStatus::NoChanges
				   && Positions(*Graph).OrderIndependentCompareEqual(AfterFirst);
		if (!Out.bStable) { AddInfo(FString::Printf(TEXT("press two (rule %d): %s"), RuleValue, *Second.Message)); }
		return true;
	};

	FOutcome Off;
	FOutcome On;
	if (!TestTrue(TEXT("the graph formats with the rule off"), FormatCopy(0, TEXT("DeepLeftOff"), Off)))
	{
		return false;
	}
	if (!TestTrue(TEXT("the graph formats with the rule on"), FormatCopy(4, TEXT("DeepLeftOn"), On))) { return false; }
	AddInfo(
		FString::Printf(
			TEXT("pure-to-pure links not pointing right: off %d, on %d; overlaps: off %d, on %d"),
			Off.NotForward,
			On.NotForward,
			Off.Overlaps,
			On.Overlaps
		)
	);
	TestTrue(TEXT("with the rule off most inputs of inputs stack below their reader"), Off.NotForward >= 20);
	TestTrue(TEXT("with the rule on at least half of those links point right"), On.NotForward * 2 <= Off.NotForward);
	TestTrue(TEXT("the rule adds no overlaps"), On.Overlaps <= Off.Overlaps);
	TestTrue(TEXT("with the rule on press two moves nothing"), On.bStable);
	return true;
}

/** Sets console variables for one test and restores their previous values. */
class FScopedExperimentSwitches
{
public:
	bool Set(const TCHAR* Name, const int32 Value)
	{
		IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		if (Variable == nullptr) { return false; }
		if (!Previous.Contains(Variable)) { Previous.Add(Variable, Variable->GetInt()); }
		Variable->Set(Value, ECVF_SetByCode);
		return true;
	}

	~FScopedExperimentSwitches()
	{
		for (const TPair<IConsoleVariable*, int32>& Entry : Previous)
		{
			Entry.Key->Set(Entry.Value, ECVF_SetByCode);
		}
	}

private:
	TMap<IConsoleVariable*, int32> Previous;
};

[[nodiscard]]
UEdGraph* FindNamedGraph(UBlueprint& Blueprint, const FName GraphName)
{
	TArray<UEdGraph*> Graphs;
	Blueprint.GetAllGraphs(Graphs);
	for (UEdGraph* Graph : Graphs)
	{
		if (Graph != nullptr && Graph->GetFName() == GraphName) { return Graph; }
	}
	return nullptr;
}

/** Every exec link between semantic nodes, followed through reroutes: "source.pin->reader.pin". */
[[nodiscard]]
TSet<FString> CollectLogicalExecLinks(const UEdGraph& Graph)
{
	TSet<FString> Links;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				continue;
			}
			TArray<const UEdGraphPin*> Pending(Pin->LinkedTo);
			TSet<const UEdGraphNode*> Seen;
			while (!Pending.IsEmpty())
			{
				const UEdGraphPin* Linked = Pending.Pop(EAllowShrinking::No);
				const UEdGraphNode* Target = Linked != nullptr ? Linked->GetOwningNode() : nullptr;
				if (Target == nullptr) { continue; }
				if (Target->IsA<UK2Node_Knot>())
				{
					if (Seen.Contains(Target)) { continue; }
					Seen.Add(Target);
					for (const UEdGraphPin* KnotPin : Target->Pins)
					{
						if (KnotPin != nullptr && KnotPin->Direction == EGPD_Output)
						{
							Pending.Append(KnotPin->LinkedTo);
						}
					}
					continue;
				}
				Links.Add(
					FString::Printf(
						TEXT("%s.%s->%s.%s"),
						*Node->GetName(),
						*Pin->PinName.ToString(),
						*Target->GetName(),
						*Linked->PinName.ToString()
					)
				);
			}
		}
	}
	return Links;
}

/** One copy of a corpus graph formatted twice with the current switches. */
struct FTwoPressOutcome
{
	bool bFormatted = false;
	bool bStable = false;
	int32 GeneratedKnots = 0;
	/** Generated reroutes whose chain ends at an exec input that other wires also reach. */
	int32 MergeRouteKnots = 0;
	bool bExecLinksKept = false;
	FString SecondMessage;
	/** After press one: semantic nodes whose boxes overlap. */
	int32 Overlaps = 0;
	/** After press one: links from a pure node into a pure reader whose source does not end left of it. */
	int32 PureLinksNotForward = 0;
	/** After press one: summed vertical distance between the ends of every delegate link. */
	double DelegateRise = 0.0;
	/** After press one: comment pairs that overlap where neither holds the other. */
	int32 CommentOverlaps = 0;
	/** After press one: generated reroutes that sit below the bottom of every other node. */
	int32 GeneratedKnotsBelowNodes = 0;
	/** After press one: user reroutes that sit below the bottom of every other node. */
	int32 UserKnotsBelowNodes = 0;
};

void MeasurePressOne(const UEdGraph& Graph, FTwoPressOutcome& Out)
{
	const FGraphGeometrySnapshot Geometry = MeasureCorpusGeometry(Graph);
	const auto SizeOf = [&Geometry](const UEdGraphNode& Node)
	{
		const FGraphNodeGeometrySnapshot* Measured = Geometry.FindNode(&Node);
		return Measured != nullptr && Measured->HasBounds() ? FVector2D(Measured->Bounds->GetSize())
															: FVector2D::ZeroVector;
	};
	TArray<FBox2D> Boxes;
	TArray<FBox2D> CommentBoxes;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node != nullptr && Node->IsA<UEdGraphNode_Comment>())
		{
			const FVector2D Min(Node->NodePosX, Node->NodePosY);
			CommentBoxes.Add(FBox2D(Min, Min + FVector2D(Node->NodeWidth, Node->NodeHeight)));
		}
		if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
		const FVector2D Size = SizeOf(*Node);
		const FVector2D Min(Node->NodePosX, Node->NodePosY);
		if (!Size.IsNearlyZero()) { Boxes.Add(FBox2D(Min + FVector2D(1.0, 1.0), Min + Size - FVector2D(1.0, 1.0))); }
		const UK2Node* K2Node = Cast<UK2Node>(Node.Get());
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* Linked : Pin->LinkedTo)
			{
				const UEdGraphNode* Reader = Linked != nullptr ? Linked->GetOwningNode() : nullptr;
				if (Reader == nullptr) { continue; }
				if (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate)
				{
					Out.DelegateRise += FMath::Abs(static_cast<double>(Reader->NodePosY - Node->NodePosY));
				}
				const UK2Node* PureReader = Cast<UK2Node>(Reader);
				if (K2Node != nullptr && K2Node->IsNodePure() && PureReader != nullptr && PureReader->IsNodePure())
				{
					Out.PureLinksNotForward += Node->NodePosX + SizeOf(*Node).X > Reader->NodePosX ? 1 : 0;
				}
			}
		}
	}
	for (int32 A = 0; A < Boxes.Num(); ++A)
	{
		for (int32 B = A + 1; B < Boxes.Num(); ++B)
		{
			Out.Overlaps += Boxes[A].Intersect(Boxes[B]) ? 1 : 0;
		}
	}
	double NodesBottom = -TNumericLimits<double>::Max();
	for (const FBox2D& Box : Boxes)
	{
		NodesBottom = FMath::Max(NodesBottom, Box.Max.Y);
	}
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node.Get());
		if (Knot != nullptr && Knot->NodePosY > NodesBottom)
		{
			++(FK2RerouteRouter::IsGeneratedRerouteNode(Knot) ? Out.GeneratedKnotsBelowNodes : Out.UserKnotsBelowNodes);
		}
	}
	const auto Holds = [](const FBox2D& Outer, const FBox2D& Inner)
	{
		return Outer.Min.X <= Inner.Min.X && Outer.Min.Y <= Inner.Min.Y && Inner.Max.X <= Outer.Max.X
			&& Inner.Max.Y <= Outer.Max.Y;
	};
	for (int32 A = 0; A < CommentBoxes.Num(); ++A)
	{
		for (int32 B = A + 1; B < CommentBoxes.Num(); ++B)
		{
			const FBox2D& First = CommentBoxes[A];
			const FBox2D& Second = CommentBoxes[B];
			const bool bApart = First.Max.X <= Second.Min.X || Second.Max.X <= First.Min.X
							 || First.Max.Y <= Second.Min.Y || Second.Max.Y <= First.Min.Y;
			Out.CommentOverlaps += !bApart && !Holds(First, Second) && !Holds(Second, First) ? 1 : 0;
		}
	}
}

[[nodiscard]]
FTwoPressOutcome FormatTwice(UBlueprint& Source, const UEdGraph& SourceGraph, const TCHAR* Label, const bool bDocument = true)
{
	FTwoPressOutcome Out;
	UBlueprint* Working = DuplicateBlueprintKeepingName(Source, Label);
	UEdGraph* Graph = Working != nullptr ? FindDuplicatedGraph(*Working, SourceGraph) : nullptr;
	TSet<UEdGraphNode*> Scope;
	int32 RealNodeCount = 0;
	if (Graph == nullptr || !BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return Out; }
	const TSet<FString> LinksBefore = CollectLogicalExecLinks(*Graph);
	UFormatterSettings* Settings = MakeCorpusSettings(bDocument);
	const FK2FormatResult First = FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
	Out.bFormatted = First.Status == EK2FormatStatus::Formatted;
	if (!Out.bFormatted) { return Out; }
	const TSet<FString> LinksAfter = CollectLogicalExecLinks(*Graph);
	Out.bExecLinksKept = LinksBefore.Num() == LinksAfter.Num() && LinksBefore.Includes(LinksAfter);
	MeasurePressOne(*Graph, Out);
	TMap<FString, FIntPoint> AfterFirst;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
	{
		if (Node == nullptr) { continue; }
		AfterFirst.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY));
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node.Get());
		if (Knot == nullptr || !FK2RerouteRouter::IsGeneratedRerouteNode(Knot)) { continue; }
		++Out.GeneratedKnots;
		const UEdGraphPin* Output = Knot->GetOutputPin();
		const UEdGraphPin* Reader = Output != nullptr && Output->LinkedTo.Num() == 1 ? Output->LinkedTo[0] : nullptr;
		if (Reader != nullptr && !Reader->GetOwningNode()->IsA<UK2Node_Knot>()
			&& Reader->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec && Reader->LinkedTo.Num() > 1)
		{
			++Out.MergeRouteKnots;
		}
	}
	Scope.Reset();
	if (!BuildFormattingScope(*Graph, Scope, RealNodeCount)) { return Out; }
	const FK2FormatResult Second = FK2GraphFormatter::Format(*Graph, MeasureCorpusGeometry(*Graph), Scope, true, *Settings);
	Out.SecondMessage = Second.Message;
	TMap<FString, FIntPoint> AfterSecond;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
	{
		if (Node != nullptr) { AfterSecond.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY)); }
	}
	Out.bStable = Second.Status == EK2FormatStatus::NoChanges && AfterSecond.OrderIndependentCompareEqual(AfterFirst);
	return Out;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusLaneRetryTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.LaneRetry.TetherSurfaceValid",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusLaneRetryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run78: with these three switches press two added 6 reroutes here; a lane was found only once
	// a later wire's lane existed.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(
			TEXT("the switches exist"),
			Switches.Set(TEXT("GraphFormatter.Experiment.RankLoopBodies"), 1)
				&& Switches.Set(TEXT("GraphFormatter.Experiment.ExecRerouteInstall"), 1)
				&& Switches.Set(TEXT("GraphFormatter.Experiment.DeepInputsGrowLeft"), 4)
				&& Switches.Set(TEXT("GraphFormatter.Experiment.LaneRetry"), 0)
		))
	{
		return false;
	}
	const TCHAR* ObjectPath = TEXT(
		"/Game/Maps/Prototypes/LightSatAdventures/Blueprints/SalvageTether/BPA_TetherAnchorPoint.BPA_TetherAnchorPoint"
	);
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	const UEdGraph* SourceGraph = FindNamedGraph(*Source, TEXT("IsSurfaceValid"));
	if (!TestNotNull(TEXT("the IsSurfaceValid graph exists"), SourceGraph)) { return false; }

	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("LaneRetryOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.LaneRetry"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("LaneRetryOn"));
	AddInfo(
		FString::Printf(
			TEXT("retry off: stable %d, knots %d, press two '%s'; retry on: stable %d, knots %d, press two '%s'"),
			Off.bStable,
			Off.GeneratedKnots,
			*Off.SecondMessage,
			On.bStable,
			On.GeneratedKnots,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with retry off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with retry on press two changes nothing"), On.bStable);
	TestTrue(TEXT("exec links are kept"), On.bExecLinksKept);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusMergeReroutesTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.MergeReroutes.HoveredActor",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusMergeReroutesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run81: exec wires into Broadcast inputs that other wires also reach ran under the spine nodes.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(
			TEXT("the switches exist"),
			Switches.Set(TEXT("GraphFormatter.Experiment.ExecRerouteInstall"), 1)
				&& Switches.Set(TEXT("GraphFormatter.Experiment.MergeReroutes"), 0)
		))
	{
		return false;
	}
	const TCHAR* ObjectPath = TEXT("/Game/Services/World/DS_HoveredActor.DS_HoveredActor");
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return false;
	}
	const UEdGraph* SourceGraph = FindNamedGraph(*Source, TEXT("EventGraph"));
	if (!TestNotNull(TEXT("the EventGraph exists"), SourceGraph)) { return false; }

	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("MergeOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.MergeReroutes"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("MergeOn"));
	AddInfo(
		FString::Printf(
			TEXT("merge off: knots %d into merges %d; merge on: knots %d into merges %d, stable %d, press two '%s'"),
			Off.GeneratedKnots,
			Off.MergeRouteKnots,
			On.GeneratedKnots,
			On.MergeRouteKnots,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestEqual(TEXT("with the switch off no route ends at a merge input"), Off.MergeRouteKnots, 0);
	TestTrue(TEXT("with the switch on some routes end at a merge input"), On.MergeRouteKnots > 0);
	TestTrue(TEXT("with the switch on every exec link is kept"), On.bExecLinksKept);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

/** The Document switches of the 2026-12-04 corpus runs (run92), before the switch under test is set. */
[[nodiscard]]
bool SetRun92Switches(FScopedExperimentSwitches& Switches)
{
	return Switches.Set(TEXT("GraphFormatter.Experiment.RankLoopBodies"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.ExecRerouteInstall"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.DeepInputsGrowLeft"), 4)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.LaneRetry"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.MergeReroutes"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.StackFootprintAnchors"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.WideInputsGrowLeft"), 2)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.LeftInputsAlignToPins"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.NestedCommentsGrowParents"), 1)
		&& Switches.Set(TEXT("GraphFormatter.Experiment.BoundEventsFollowBinder"), 1);
}

/** Loads a corpus Blueprint and one of its graphs, or reports which is missing. */
[[nodiscard]]
const UEdGraph* LoadCorpusGraph(FAutomationTestBase& Test, const TCHAR* ObjectPath, const TCHAR* GraphName, UBlueprint*& OutSource)
{
	OutSource = LoadObject<UBlueprint>(nullptr, ObjectPath);
	if (OutSource == nullptr)
	{
		Test.AddError(FString::Printf(TEXT("Could not load '%s'."), ObjectPath));
		return nullptr;
	}
	const UEdGraph* Graph = FindNamedGraph(*OutSource, GraphName);
	if (Graph == nullptr) { Test.AddError(FString::Printf(TEXT("'%s' has no graph '%s'."), ObjectPath, GraphName)); }
	return Graph;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusStackFootprintAnchorsTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.StackFootprintAnchors.TriangulatorConvertMesh",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusStackFootprintAnchorsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run65-run81: three Distance/float chains that nothing reads were placed on each other's stacks.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switch exists"), Switches.Set(TEXT("GraphFormatter.Experiment.StackFootprintAnchors"), 0)))
	{
		return false;
	}
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this,
		TEXT("/Game/Blueprints/CommandChair/Triangulator/BP_Triangulator_ToolMode.BP_Triangulator_ToolMode"),
		TEXT("ConvertMeshToTriangles"),
		Source
	);
	if (SourceGraph == nullptr) { return false; }
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("FootprintOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.StackFootprintAnchors"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("FootprintOn"));
	AddInfo(
		FString::Printf(TEXT("overlaps: off %d, on %d; on stable %d '%s'"), Off.Overlaps, On.Overlaps, On.bStable, *On.SecondMessage)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch off the unread chains overlap"), Off.Overlaps > 0);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusNestedCommentsGrowParentsTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.NestedCommentsGrowParents.Dial",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusNestedCommentsGrowParentsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run84: a nested comment grew around nodes it enclosed after its parent was sized; press two grew the parent.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this, TEXT("/Game/Blueprints/AdvancedInteraction/Twist/BP_AdvInt_Dial.BP_AdvInt_Dial"), TEXT("EventGraph"), Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.NestedCommentsGrowParents"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("NestedOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.NestedCommentsGrowParents"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("NestedOn"));
	AddInfo(
		FString::Printf(
			TEXT("off: stable %d '%s'; on: stable %d '%s'"), Off.bStable, *Off.SecondMessage, On.bStable, *On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusWideInputsGrowLeftTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.WideInputsGrowLeft.CrystalNode",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusWideInputsGrowLeftTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run81: twenty getters stacked below two Make Array nodes looped back to their pins (92 crossings).
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this,
		TEXT("/Game/Blueprints/Crafting/BP_CraftingResource_HyperspaceCrystalNode.BP_CraftingResource_HyperspaceCrystalNode"),
		TEXT("UserConstructionScript"),
		Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.WideInputsGrowLeft"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("WideOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.WideInputsGrowLeft"), 2);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("WideOn"));
	AddInfo(
		FString::Printf(
			TEXT("pure links not forward: off %d, on %d; overlaps on %d; on stable %d '%s'"),
			Off.PureLinksNotForward,
			On.PureLinksNotForward,
			On.Overlaps,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch off the getters loop back into Make Array"), Off.PureLinksNotForward >= 20);
	TestEqual(TEXT("with the switch on every getter ends left of its Make Array"), On.PureLinksNotForward, 0);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusBoundEventsFollowBinderTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.BoundEventsFollowBinder.TravelBubble",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusBoundEventsFollowBinderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run90: delegate wires from bound events ran up the page across other subsections (27 under nodes).
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this, TEXT("/Game/Blueprints/HyperspaceTravel/BP_TravelBubble.BP_TravelBubble"), TEXT("EventGraph"), Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.BoundEventsFollowBinder"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("BoundOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.BoundEventsFollowBinder"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("BoundOn"));
	AddInfo(
		FString::Printf(
			TEXT("delegate rise: off %.0f, on %.0f; overlaps on %d; on stable %d '%s'"),
			Off.DelegateRise,
			On.DelegateRise,
			On.Overlaps,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("the graph has delegate links"), Off.DelegateRise > 0.0);
	TestTrue(TEXT("with the switch on delegate links rise at most half as far"), On.DelegateRise * 2.0 <= Off.DelegateRise);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on exec links are kept"), On.bExecLinksKept);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusTidyKeepsAuthoredFramesTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.TidyKeepsAuthoredFrames.Notifications",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusTidyKeepsAuthoredFramesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// tidy_v2af: a kept subsection's comments were refitted with the full padding; the user's boxes sat
	// closer than that, so three pairs overlapped.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this,
		TEXT("/Game/UI/Notifications/UT_Notifications.UT_Notifications"),
		TEXT("Expired notifications are deleted when new notifications arrive"),
		Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.TidyKeepsAuthoredFrames"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("FramesOff"), false);
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.TidyKeepsAuthoredFrames"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("FramesOn"), false);
	AddInfo(
		FString::Printf(
			TEXT("comment overlaps: off %d, on %d; node overlaps on %d; on stable %d '%s'"),
			Off.CommentOverlaps,
			On.CommentOverlaps,
			On.Overlaps,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("Tidy formats the graph with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch off comment boxes overlap"), Off.CommentOverlaps > 0);
	TestEqual(TEXT("with the switch on no comment boxes overlap"), On.CommentOverlaps, 0);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on exec links are kept"), On.bExecLinksKept);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusLanesNearerSideTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.LanesNearerSide.PushCommands",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusLanesNearerSideTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run94: Branch False ran down past the getter stacks to a lane below every node and back up to
	// AddHUDWidget; the rows above the spine were empty.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this,
		TEXT("/Game/Blueprints/LightSatPawn/Services/BPC_LightSatCommands.BPC_LightSatCommands"),
		TEXT("PushCommands"),
		Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.LanesNearerSide"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("NearerOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.LanesNearerSide"), 2);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("NearerOn"));
	AddInfo(
		FString::Printf(
			TEXT("reroutes below every node: off %d, on %d; knots on %d; overlaps on %d; on stable %d '%s'"),
			Off.GeneratedKnotsBelowNodes,
			On.GeneratedKnotsBelowNodes,
			On.GeneratedKnots,
			On.Overlaps,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch off the lane runs below every node"), Off.GeneratedKnotsBelowNodes > 0);
	TestEqual(TEXT("with the switch on no reroute sits below every node"), On.GeneratedKnotsBelowNodes, 0);
	TestTrue(TEXT("with the switch on the wire still has a lane"), On.GeneratedKnots > 0);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on exec links are kept"), On.bExecLinksKept);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2CorpusLaneChainsStraightFirstTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.LaneChainsStraightFirst.PickRandomGridLocation",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2CorpusLaneChainsStraightFirstTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// run98: the one reroute between For Each Loop and Add Unique went to a lane below every node, so its
	// wire dropped past Get (a copy) and rose back up through Print String's column.
	FScopedExperimentSwitches Switches;
	if (!TestTrue(TEXT("the switches exist"), SetRun92Switches(Switches))) { return false; }
	UBlueprint* Source = nullptr;
	const UEdGraph* SourceGraph = LoadCorpusGraph(
		*this,
		TEXT("/Game/Developers/rcbur/Experiments/RadialGrid/__TEST_BP_Grid_Radial.__TEST_BP_Grid_Radial"),
		TEXT("PickRandomGridLocation"),
		Source
	);
	if (SourceGraph == nullptr) { return false; }
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.LaneChainsStraightFirst"), 0);
	const FTwoPressOutcome Off = FormatTwice(*Source, *SourceGraph, TEXT("StraightOff"));
	(void)Switches.Set(TEXT("GraphFormatter.Experiment.LaneChainsStraightFirst"), 1);
	const FTwoPressOutcome On = FormatTwice(*Source, *SourceGraph, TEXT("StraightOn"));
	AddInfo(
		FString::Printf(
			TEXT("user reroutes below every node: off %d, on %d; overlaps on %d; on stable %d '%s'"),
			Off.UserKnotsBelowNodes,
			On.UserKnotsBelowNodes,
			On.Overlaps,
			On.bStable,
			*On.SecondMessage
		)
	);
	TestTrue(TEXT("the graph formats with the switch off and on"), Off.bFormatted && On.bFormatted);
	TestTrue(TEXT("with the switch off a reroute sits below every node"), Off.UserKnotsBelowNodes > 0);
	TestEqual(TEXT("with the switch on no reroute sits below every node"), On.UserKnotsBelowNodes, 0);
	TestEqual(TEXT("with the switch on no nodes overlap"), On.Overlaps, 0);
	TestTrue(TEXT("with the switch on exec links are kept"), On.bExecLinksKept);
	TestTrue(TEXT("with the switch on press two changes nothing"), On.bStable);
	return true;
}
} // namespace GraphFormatter::K2::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
