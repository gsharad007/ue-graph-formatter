/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterGraph.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "BehaviorTree/BehaviorTree.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "FastAndSimplePositioningStrategy.h"
#include "Formatter.h"
#include "FormatterBlueprintLibrary.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "K2Node_Knot.h"
#include "MaterialEditor/PreviewMaterial.h"
#include "Materials/Material.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "PriorityPositioningStrategy.h"
#include "Templates/UniquePtr.h"
#include "UEGraphAdapter.h"
#include "UObject/Package.h"

namespace GraphFormatter::GenericLayoutTests
{
namespace
{
constexpr double LayoutTolerance = 0.01;
constexpr double PinRowFraction = 0.5;
constexpr int32 WideLayerGap = 340;
constexpr int32 WideNodeGap = 420;
constexpr int32 PlaceBlockLayerGap = 100;
constexpr int32 PlaceBlockNodeGap = 37;
constexpr int32 GuidPropertySeed = 20261212;
constexpr int32 GuidPropertyIterations = 2000;
constexpr uint32 GuidFieldValues[] = { 0U, 1U, 0x7FFFFFFFU, 0x80000000U, 0xFFFFFFFFU };
const FVector2D NativeNodeSize(100.0, 50.0);
const FVector2D LibraryNodeSize(120.0, 60.0);

class FNativeNodes
{
public:
	[[nodiscard]]
	FFormatterNode* Add(const FVector2D Position)
	{
		FFormatterNode* Node = Owned.Add_GetRef(MakeUnique<FFormatterNode>()).Get();
		Node->Size = NativeNodeSize;
		Node->OriginalNode = Node;
		Node->InitPosition(Position);
		return Node;
	}

private:
	TArray<TUniquePtr<FFormatterNode>> Owned;
};

FFormatterPin* AddNativePin(FFormatterNode& Node, const EFormatterPinDirection Direction, const FVector2D Offset)
{
	FFormatterPin* Pin = new FFormatterPin();
	Pin->Guid = FGuid::NewGuid();
	Pin->Direction = Direction;
	Pin->OwningNode = &Node;
	Pin->NodeOffset = Offset;
	Node.AddPin(Pin);
	return Pin;
}

void ConnectNative(FFormatterNode& From, FFormatterNode& To)
{
	FFormatterPin* Out =
		AddNativePin(From, EFormatterPinDirection::Out, FVector2D(From.Size.X, From.Size.Y * PinRowFraction));
	FFormatterPin* In = AddNativePin(To, EFormatterPinDirection::In, FVector2D(0.0, To.Size.Y * PinRowFraction));
	From.Connect(Out, In);
	To.Connect(In, Out);
}

[[nodiscard]]
FBox2D NodeBox(const FFormatterNode& Node)
{ return FBox2D(Node.GetPosition(), Node.GetPosition() + Node.Size); }

[[nodiscard]]
FBox2D UnionOfLayers(const TArray<TArray<FFormatterNode*>>& Layers)
{
	FBox2D Result(ForceInit);
	for (const TArray<FFormatterNode*>& Layer : Layers)
	{
		for (const FFormatterNode* Node : Layer)
		{
			Result += NodeBox(*Node);
		}
	}
	return Result;
}

void TestSameBox(FAutomationTestBase& Test, const FString& What, const FBox2D& Actual, const FBox2D& Expected)
{
	Test.TestTrue(
		*FString::Printf(TEXT("%s (actual %s, expected %s)"), *What, *Actual.ToString(), *Expected.ToString()),
		Actual.bIsValid == Expected.bIsValid && Actual.Min.Equals(Expected.Min, LayoutTolerance)
			&& Actual.Max.Equals(Expected.Max, LayoutTolerance)
	);
}

enum class ELeadingLayer : uint8
{
	None,
	Empty,
};

struct FNativeDiamond
{
	FNativeNodes Nodes;
	TArray<TArray<FFormatterNode*>> Layers;
	FFormatterNode* First = nullptr;
};

[[nodiscard]]
FNativeDiamond MakeNativeDiamond(const ELeadingLayer LeadingLayer)
{
	FNativeDiamond Result;
	FFormatterNode* Source = Result.Nodes.Add(FVector2D(40.0, 30.0));
	FFormatterNode* Upper = Result.Nodes.Add(FVector2D(300.0, 0.0));
	FFormatterNode* Lower = Result.Nodes.Add(FVector2D(300.0, 200.0));
	FFormatterNode* Sink = Result.Nodes.Add(FVector2D(600.0, 100.0));
	ConnectNative(*Source, *Upper);
	ConnectNative(*Source, *Lower);
	ConnectNative(*Upper, *Sink);
	ConnectNative(*Lower, *Sink);
	if (LeadingLayer == ELeadingLayer::Empty) { Result.Layers.AddDefaulted(); }
	Result.Layers.Add(TArray<FFormatterNode*>{ Source });
	Result.Layers.Add(TArray<FFormatterNode*>{ Upper, Lower });
	Result.Layers.Add(TArray<FFormatterNode*>{ Sink });
	FFormatterNode::CalculatePinsIndex(Result.Layers);
	Result.First = Source;
	return Result;
}

[[nodiscard]]
FFormatterGraphConfig MakeNativeConfig(const EFormatterLayoutDirection Direction)
{
	FFormatterGraphConfig Config;
	Config.LayoutDirection = Direction;
	return Config;
}

template<typename TRunStrategy>
void TestStrategyAnchorsFirstNode(
	FAutomationTestBase& Test, const TCHAR* Label, FNativeDiamond& Fixture, const TRunStrategy& RunStrategy
)
{
	const FVector2D FirstBefore = Fixture.First->GetPosition();
	const FBox2D TotalBound = RunStrategy(Fixture.Layers);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: the first node keeps its position"), Label),
		Fixture.First->GetPosition().Equals(FirstBefore, LayoutTolerance)
	);
	TestSameBox(
		Test,
		FString::Printf(TEXT("%s: the total bound is the union of the nodes"), Label),
		TotalBound,
		UnionOfLayers(Fixture.Layers)
	);
}

struct FLibraryFan
{
	UFormatterGraph* Graph = nullptr;
	UFormatterNode* Source = nullptr;
	UFormatterNode* Upper = nullptr;
	UFormatterNode* Lower = nullptr;
};

void ConnectLibrary(UFormatterNode* From, UFormatterNode* To)
{
	UGraphLayoutLibrary::Connect(
		UGraphLayoutLibrary::AddPin(
			From, FVector2D(LibraryNodeSize.X, LibraryNodeSize.Y * PinRowFraction), EFormatterPinDirection::Out
		),
		UGraphLayoutLibrary::AddPin(To, FVector2D(0.0, LibraryNodeSize.Y * PinRowFraction), EFormatterPinDirection::In)
	);
}

[[nodiscard]]
FLibraryFan MakeLibraryFan()
{
	FLibraryFan Result;
	Result.Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	Result.Source = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(0.0, 100.0), LibraryNodeSize);
	Result.Upper = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(400.0, 0.0), LibraryNodeSize);
	Result.Lower = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(400.0, 200.0), LibraryNodeSize);
	ConnectLibrary(Result.Source, Result.Upper);
	ConnectLibrary(Result.Source, Result.Lower);
	return Result;
}

struct FFanGaps
{
	double LayerGap = 0.0;
	double NodeGap = 0.0;
};

[[nodiscard]]
TOptional<FFanGaps> MeasureFanGaps(const FLibraryFan& Fan)
{
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Fan.Graph);
	const FBox2D* Source = Bounds.Find(Fan.Source);
	const FBox2D* Upper = Bounds.Find(Fan.Upper);
	const FBox2D* Lower = Bounds.Find(Fan.Lower);
	if (Source == nullptr || Upper == nullptr || Lower == nullptr) { return {}; }
	FFanGaps Gaps;
	Gaps.LayerGap = FMath::Min(Upper->Min.X, Lower->Min.X) - Source->Max.X;
	Gaps.NodeGap = FMath::Max(Upper->Min.Y, Lower->Min.Y) - FMath::Min(Upper->Max.Y, Lower->Max.Y);
	return Gaps;
}

void TestFanFollowsSettings(
	FAutomationTestBase& Test, const TCHAR* Label, const FLibraryFan& Fan, const FGraphFormatterSettings& Settings
)
{
	const TOptional<FFanGaps> Gaps = MeasureFanGaps(Fan);
	if (!Gaps.IsSet())
	{
		Test.AddError(FString::Printf(TEXT("%s: every node has a bound"), Label));
		return;
	}
	Test.TestEqual(
		*FString::Printf(TEXT("%s: the layer gap is the graph's horizontal spacing"), Label),
		Gaps->LayerGap,
		static_cast<double>(Settings.HorizontalSpacing),
		LayoutTolerance
	);
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: nodes in one layer are at least the graph's vertical spacing apart (gap %.1f, spacing %d)"),
			Label,
			Gaps->NodeGap,
			Settings.VerticalSpacing
		),
		Gaps->NodeGap >= Settings.VerticalSpacing - LayoutTolerance
	);
}

void TestFastAndSimpleLibraryGraph(
	FAutomationTestBase& Test, const EGraphFormatterPositioningAlgorithm Algorithm, const TCHAR* Label
)
{
	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	UFormatterNode* UpperSource = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 0.0), LibraryNodeSize);
	UFormatterNode* LowerSource = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 200.0), LibraryNodeSize);
	UFormatterNode* Middle = UGraphLayoutLibrary::AddNode(Graph, FVector2D(400.0, 100.0), LibraryNodeSize);
	UFormatterNode* Sink = UGraphLayoutLibrary::AddNode(Graph, FVector2D(800.0, 100.0), LibraryNodeSize);
	ConnectLibrary(UpperSource, Middle);
	ConnectLibrary(LowerSource, Middle);
	ConnectLibrary(Middle, Sink);
	ConnectLibrary(UpperSource, Sink);
	FGraphFormatterSettings Settings;
	Settings.PositioningAlgorithm = Algorithm;
	UGraphLayoutLibrary::ApplySettings(Graph, Settings);
	UGraphLayoutLibrary::Format(Graph);

	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Graph);
	Test.TestEqual(*FString::Printf(TEXT("%s: every added node has a bound"), Label), Bounds.Num(), 4);
	for (const TPair<UFormatterNode*, FBox2D>& Bound : Bounds)
	{
		Test.TestFalse(
			*FString::Printf(TEXT("%s: bounds are finite"), Label),
			Bound.Value.Min.ContainsNaN() || Bound.Value.Max.ContainsNaN()
		);
	}
	const double SourcesRight = FMath::Max(Bounds.FindRef(UpperSource).Max.X, Bounds.FindRef(LowerSource).Max.X);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: the sources are left of the middle layer"), Label),
		SourcesRight <= Bounds.FindRef(Middle).Min.X
	);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: the middle layer is left of the sink"), Label),
		Bounds.FindRef(Middle).Max.X <= Bounds.FindRef(Sink).Min.X
	);
	UGraphLayoutLibrary::DestroyGraph(Graph);
}

[[nodiscard]]
FFormatterLayoutSettings MakeLayoutSpacing(const int32 HorizontalSpacing, const int32 VerticalSpacing)
{
	FFormatterLayoutSettings Settings;
	Settings.HorizontalSpacing = HorizontalSpacing;
	Settings.VerticalSpacing = VerticalSpacing;
	return Settings;
}

[[nodiscard]]
FPlaceBlockSides MakePlaceBlockSides()
{
	FPlaceBlockSides Sides;
	Sides.UpstreamBound = FSlateRect(0.0f, 0.0f, 100.0f, 50.0f);
	Sides.UpstreamCenter = FVector2D(50.0, 50.0);
	Sides.DownstreamBound = FSlateRect(300.0f, 400.0f, 420.0f, 460.0f);
	Sides.DownstreamCenter = FVector2D(360.0, 400.0);
	return Sides;
}

[[nodiscard]]
UEdGraph* MakeKnotGraph()
{
	const FString PackageName = FString::Printf(
		TEXT("/Temp/GraphFormatterGenericLayoutTests/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
	);
	UPackage* Package = CreatePackage(*PackageName);
	Package->SetFlags(RF_Transient);
	UBlueprint* Blueprint = NewObject<UBlueprint>(Package, NAME_None, RF_Transient);
	UEdGraph* Graph = NewObject<UEdGraph>(Blueprint, NAME_None, RF_Transient);
	Graph->Schema = UEdGraphSchema_K2::StaticClass();
	return Graph;
}

[[nodiscard]]
UK2Node_Knot* AddKnotAt(UEdGraph& Graph, const FVector2D Position)
{
	FGraphNodeCreator<UK2Node_Knot> NodeCreator(Graph);
	UK2Node_Knot* Knot = NodeCreator.CreateNode(false);
	Knot->NodePosX = FMath::RoundToInt32(Position.X);
	Knot->NodePosY = FMath::RoundToInt32(Position.Y);
	NodeCreator.Finalize();
	return Knot;
}

void LinkKnots(UK2Node_Knot& From, UK2Node_Knot& To) { From.GetOutputPin()->MakeLinkTo(To.GetInputPin()); }

void TestSameNodeSet(
	FAutomationTestBase& Test, const TCHAR* What, const TSet<UEdGraphNode*>& Actual, const TSet<UEdGraphNode*>& Expected
)
{
	Test.TestTrue(
		*FString::Printf(TEXT("%s (got %d nodes, expected %d)"), What, Actual.Num(), Expected.Num()),
		Actual.Num() == Expected.Num() && Actual.Includes(Expected)
	);
}

class FScopedFormatterEditor
{
public:
	explicit FScopedFormatterEditor(UEdGraph& InGraph)
		: Graph(InGraph)
	{
		SAssignNew(Editor, SGraphEditor).GraphToEdit(&Graph).IsEditable(true);
		FFormatter::Instance().SetCurrentEditor(Editor.Get(), &Graph);
	}

	~FScopedFormatterEditor() { FFormatter::Instance().SetCurrentEditor(nullptr, &Graph); }

	FScopedFormatterEditor(const FScopedFormatterEditor&) = delete;
	FScopedFormatterEditor(FScopedFormatterEditor&&) = delete;
	FScopedFormatterEditor& operator=(const FScopedFormatterEditor&) = delete;
	FScopedFormatterEditor& operator=(FScopedFormatterEditor&&) = delete;

private:
	UEdGraph& Graph;
	TSharedPtr<SGraphEditor> Editor;
};

[[nodiscard]]
TMap<void*, FBox2D> FormatAdapterGraph(const TSet<UEdGraphNode*>& Nodes)
{
	const TUniquePtr<FFormatterGraph> Graph(UEGraphAdapter::Build(Nodes, FFormatterGraphConfig()));
	Graph->Format();
	return Graph->GetBoundMap();
}

[[nodiscard]]
FBox2D BoundOfNodes(const TMap<void*, FBox2D>& Bounds, const TSet<UEdGraphNode*>& Nodes)
{
	FBox2D Result(ForceInit);
	for (UEdGraphNode* Node : Nodes)
	{
		Result += Bounds.FindRef(Node);
	}
	return Result;
}

void TestComponentMatchesStandalone(
	FAutomationTestBase& Test, const TMap<void*, FBox2D>& Combined, const TSet<UEdGraphNode*>& Component
)
{
	const TMap<void*, FBox2D> Alone = FormatAdapterGraph(Component);
	TOptional<FVector2D> Shift;
	for (UEdGraphNode* Node : Component)
	{
		const FBox2D* InCombined = Combined.Find(Node);
		const FBox2D* InAlone = Alone.Find(Node);
		if (InCombined == nullptr || InAlone == nullptr)
		{
			Test.AddError(FString::Printf(TEXT("%s has a bound in both layouts"), *Node->GetName()));
			return;
		}
		if (!Shift.IsSet()) { Shift = InCombined->Min - InAlone->Min; }
		TestSameBox(
			Test,
			FString::Printf(TEXT("%s keeps its standalone component layout"), *Node->GetName()),
			*InCombined,
			InAlone->ShiftBy(*Shift)
		);
	}
}

enum class EGuidOrder : uint8
{
	Before,
	NotBefore,
};

[[nodiscard]]
EGuidOrder OrderGuidsByFields(const FGuid& A, const FGuid& B)
{
	if (A.A != B.A) { return A.A < B.A ? EGuidOrder::Before : EGuidOrder::NotBefore; }
	if (A.B != B.B) { return A.B < B.B ? EGuidOrder::Before : EGuidOrder::NotBefore; }
	if (A.C != B.C) { return A.C < B.C ? EGuidOrder::Before : EGuidOrder::NotBefore; }
	return A.D < B.D ? EGuidOrder::Before : EGuidOrder::NotBefore;
}

[[nodiscard]]
EGuidOrder OrderGuidsByOperator(const FGuid& A, const FGuid& B)
{ return A < B ? EGuidOrder::Before : EGuidOrder::NotBefore; }

[[nodiscard]]
FGuid MakeEdgeCaseGuid(FRandomStream& Stream)
{
	const auto Pick = [&Stream]()
	{ return GuidFieldValues[Stream.RandHelper(static_cast<int32>(UE_ARRAY_COUNT(GuidFieldValues)))]; };
	const uint32 A = Pick();
	const uint32 B = Pick();
	const uint32 C = Pick();
	const uint32 D = Pick();
	return FGuid(A, B, C, D);
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPriorityEmptyFirstLayerTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.PriorityHandlesEmptyFirstLayer",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FPriorityEmptyFirstLayerTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FNativeNodes Nodes;
	FFormatterNode* Source = Nodes.Add(FVector2D(40.0, 30.0));
	FFormatterNode* Sink = Nodes.Add(FVector2D(300.0, 30.0));
	ConnectNative(*Source, *Sink);
	TArray<TArray<FFormatterNode*>> Layers;
	Layers.AddDefaulted();
	Layers.Add(TArray<FFormatterNode*>{ Source });
	Layers.Add(TArray<FFormatterNode*>{ Sink });
	FFormatterNode::CalculatePinsIndex(Layers);

	// WHY: if FindFirstNode misses this node, Priority indexes the empty first layer and asserts; stop here instead.
	if (!TestTrue(
			TEXT("the first node is found past an empty first layer"), IPositioningStrategy::FindFirstNode(Layers) == Source
		))
	{
		return true;
	}
	const FVector2D SourceBefore = Source->GetPosition();
	const FPriorityPositioningStrategy Strategy(Layers, FFormatterLayoutSettings());
	TestTrue(TEXT("the first node keeps its position"), Source->GetPosition().Equals(SourceBefore, LayoutTolerance));
	TestSameBox(*this, TEXT("the total bound is the union of the nodes"), Strategy.GetTotalBound(), UnionOfLayers(Layers));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FStrategiesAnchorFirstNodeTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.StrategiesKeepFirstNodeInPlace",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FStrategiesAnchorFirstNodeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FNativeDiamond Horizontal = MakeNativeDiamond(ELeadingLayer::None);
	TestStrategyAnchorsFirstNode(
		*this,
		TEXT("Fast and Simple, horizontal"),
		Horizontal,
		[](TArray<TArray<FFormatterNode*>>& Layers)
		{
			return FFastAndSimplePositioningStrategy(Layers, MakeNativeConfig(EFormatterLayoutDirection::Horizontal))
				.GetTotalBound();
		}
	);
	FNativeDiamond Vertical = MakeNativeDiamond(ELeadingLayer::None);
	TestStrategyAnchorsFirstNode(
		*this,
		TEXT("Fast and Simple, vertical"),
		Vertical,
		[](TArray<TArray<FFormatterNode*>>& Layers)
		{
			return FFastAndSimplePositioningStrategy(Layers, MakeNativeConfig(EFormatterLayoutDirection::Vertical))
				.GetTotalBound();
		}
	);
	FNativeDiamond LeadingEmpty = MakeNativeDiamond(ELeadingLayer::Empty);
	TestStrategyAnchorsFirstNode(
		*this,
		TEXT("Fast and Simple, empty first layer"),
		LeadingEmpty,
		[](TArray<TArray<FFormatterNode*>>& Layers)
		{
			return FFastAndSimplePositioningStrategy(Layers, MakeNativeConfig(EFormatterLayoutDirection::Horizontal))
				.GetTotalBound();
		}
	);
	FNativeDiamond Priority = MakeNativeDiamond(ELeadingLayer::None);
	TestStrategyAnchorsFirstNode(
		*this,
		TEXT("Priority"),
		Priority,
		[](TArray<TArray<FFormatterNode*>>& Layers)
		{ return FPriorityPositioningStrategy(Layers, FFormatterLayoutSettings()).GetTotalBound(); }
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLibraryGraphsOwnSettingsTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.LibraryGraphsKeepTheirOwnSettings",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FLibraryGraphsOwnSettingsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphFormatterSettings Narrow;
	FGraphFormatterSettings Wide;
	Wide.HorizontalSpacing = WideLayerGap;
	Wide.VerticalSpacing = WideNodeGap;
	const FLibraryFan NarrowFan = MakeLibraryFan();
	const FLibraryFan WideFan = MakeLibraryFan();
	UGraphLayoutLibrary::ApplySettings(NarrowFan.Graph, Narrow);
	UGraphLayoutLibrary::ApplySettings(WideFan.Graph, Wide);
	UGraphLayoutLibrary::Format(NarrowFan.Graph);
	UGraphLayoutLibrary::Format(WideFan.Graph);

	TestFanFollowsSettings(*this, TEXT("graph with default settings"), NarrowFan, Narrow);
	TestFanFollowsSettings(*this, TEXT("graph with wide settings"), WideFan, Wide);
	UGraphLayoutLibrary::DestroyGraph(NarrowFan.Graph);
	UGraphLayoutLibrary::DestroyGraph(WideFan.Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FHorizontalFastAndSimpleLibraryTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.HorizontalFastAndSimpleLibraryGraphFormats",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FHorizontalFastAndSimpleLibraryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestFastAndSimpleLibraryGraph(*this, EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodMedian, TEXT("median"));
	TestFastAndSimpleLibraryGraph(*this, EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodTop, TEXT("top"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPlaceBlockHorizontalOffsetTest,
	"Project.Unit Tests.GraphFormatter.PlaceBlock.HorizontalOffsetUsesHorizontalSpacing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FPlaceBlockHorizontalOffsetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Offset = ComputePlaceBlockOffset(
		MakePlaceBlockSides(), EFormatterLayoutDirection::Horizontal, MakeLayoutSpacing(PlaceBlockLayerGap, PlaceBlockNodeGap)
	);
	const FVector2D Expected(100.0 + PlaceBlockLayerGap - 300.0, 50.0 - 400.0);
	TestTrue(
		*FString::Printf(
			TEXT("the downstream side starts one layer gap right of the upstream side (got %s, expected %s)"),
			*Offset.ToString(),
			*Expected.ToString()
		),
		Offset.Equals(Expected, LayoutTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPlaceBlockVerticalOffsetTest,
	"Project.Unit Tests.GraphFormatter.PlaceBlock.VerticalOffsetUsesVerticalSpacing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FPlaceBlockVerticalOffsetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Offset = ComputePlaceBlockOffset(
		MakePlaceBlockSides(), EFormatterLayoutDirection::Vertical, MakeLayoutSpacing(PlaceBlockLayerGap, PlaceBlockNodeGap)
	);
	const FVector2D Expected(50.0 - 360.0, 50.0 + PlaceBlockNodeGap - 400.0);
	TestTrue(
		*FString::Printf(
			TEXT("the downstream side starts one vertical spacing below the upstream side (got %s, expected %s)"),
			*Offset.ToString(),
			*Expected.ToString()
		),
		Offset.Equals(Expected, LayoutTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPlaceBlockWalkDirectionTest,
	"Project.Unit Tests.GraphFormatter.PlaceBlock.WalkFollowsDirectionOnEveryHop",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FPlaceBlockWalkDirectionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeKnotGraph();
	UK2Node_Knot* Head = AddKnotAt(*Graph, FVector2D(0.0, 0.0));
	UK2Node_Knot* Upstream = AddKnotAt(*Graph, FVector2D(200.0, 0.0));
	UK2Node_Knot* Selected = AddKnotAt(*Graph, FVector2D(400.0, 0.0));
	UK2Node_Knot* Consumer = AddKnotAt(*Graph, FVector2D(600.0, 0.0));
	UK2Node_Knot* Tail = AddKnotAt(*Graph, FVector2D(800.0, 0.0));
	LinkKnots(*Head, *Upstream);
	LinkKnots(*Upstream, *Selected);
	LinkKnots(*Selected, *Consumer);
	LinkKnots(*Consumer, *Tail);
	LinkKnots(*Upstream, *Consumer);

	const TSet<UEdGraphNode*> Selection{ Selected };
	const TSet<UEdGraphNode*> Downstream = UEGraphAdapter::GetNodesConnected(Selection, EFormatterPinDirection::Out);
	TestSameNodeSet(*this, TEXT("the downstream walk reaches only downstream nodes"), Downstream, { Consumer, Tail });
	TestFalse(TEXT("the bypass edge does not pull the upstream node downstream"), Downstream.Contains(Upstream));

	const TSet<UEdGraphNode*> Providers = UEGraphAdapter::GetNodesConnected(Selection, EFormatterPinDirection::In);
	TestSameNodeSet(*this, TEXT("the upstream walk reaches only upstream nodes"), Providers, { Upstream, Head });
	TestFalse(TEXT("the bypass edge does not pull the consumer upstream"), Providers.Contains(Consumer));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGuidOrderPropertyTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.GuidOrderMatchesFieldOrderProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGuidOrderPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRandomStream Stream(GuidPropertySeed);
	for (int32 Iteration = 0; Iteration < GuidPropertyIterations; ++Iteration)
	{
		const FGuid Left = MakeEdgeCaseGuid(Stream);
		const FGuid Right = MakeEdgeCaseGuid(Stream);
		if (OrderGuidsByFields(Left, Right) != OrderGuidsByOperator(Left, Right))
		{
			AddError(
				FString::Printf(
					TEXT("seed %d, iteration %d: field order and FGuid::operator< disagree for %s and %s"),
					GuidPropertySeed,
					Iteration,
					*Left.ToString(EGuidFormats::DigitsWithHyphens),
					*Right.ToString(EGuidFormats::DigitsWithHyphens)
				)
			);
			return true;
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUpperNodesTieBreakTest,
	"Project.Unit Tests.GraphFormatter.GenericLayout.UpperNodesTieBreakOnGuid",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FUpperNodesTieBreakTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FNativeNodes Nodes;
	FFormatterNode* Reader = Nodes.Add(FVector2D(400.0, 0.0));
	FFormatterNode* Leading = Nodes.Add(FVector2D(0.0, 0.0));
	FFormatterNode* HighD = Nodes.Add(FVector2D(0.0, 100.0));
	FFormatterNode* LowD = Nodes.Add(FVector2D(0.0, 200.0));
	FFormatterNode* HighA = Nodes.Add(FVector2D(0.0, 300.0));
	Leading->Guid = FGuid(0xFFFFFFFFU, 0U, 0U, 0U);
	HighD->Guid = FGuid(0U, 5U, 0U, 1U);
	LowD->Guid = FGuid(0U, 5U, 0U, 0U);
	HighA->Guid = FGuid(1U, 0U, 0U, 0U);
	Leading->IndexInLayer = 0;
	HighD->IndexInLayer = 1;
	LowD->IndexInLayer = 1;
	HighA->IndexInLayer = 1;
	for (FFormatterNode* Upper : { HighA, HighD, Leading, LowD })
	{
		ConnectNative(*Upper, *Reader);
	}
	const TArray<FFormatterNode*> Expected{ Leading, LowD, HighD, HighA };
	TestTrue(TEXT("uppers sort by index in layer, then by Guid fields A, B, C, D"), Reader->GetUppers() == Expected);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAdapterComponentsTest,
	"Project.Unit Tests.GraphFormatter.Adapter.ComponentsMatchStandaloneLayout",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FAdapterComponentsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	if (!FSlateApplication::IsInitialized())
	{
		AddError(TEXT("Slate is not initialized."));
		return true;
	}
	UEdGraph* Graph = MakeKnotGraph();
	UK2Node_Knot* FirstSource = AddKnotAt(*Graph, FVector2D(0.0, 0.0));
	UK2Node_Knot* FirstSink = AddKnotAt(*Graph, FVector2D(400.0, 0.0));
	UK2Node_Knot* SecondSource = AddKnotAt(*Graph, FVector2D(0.0, 300.0));
	UK2Node_Knot* SecondSink = AddKnotAt(*Graph, FVector2D(400.0, 300.0));
	UK2Node_Knot* Single = AddKnotAt(*Graph, FVector2D(0.0, 600.0));
	LinkKnots(*FirstSource, *FirstSink);
	LinkKnots(*SecondSource, *SecondSink);
	const TSet<UEdGraphNode*> FirstComponent{ FirstSource, FirstSink };
	const TSet<UEdGraphNode*> SecondComponent{ SecondSource, SecondSink };
	const TSet<UEdGraphNode*> SingleComponent{ Single };
	const TSet<UEdGraphNode*> All = FirstComponent.Union(SecondComponent).Union(SingleComponent);

	const FScopedFormatterEditor Editor(*Graph);
	const TMap<void*, FBox2D> Combined = FormatAdapterGraph(All);
	TestEqual(TEXT("every selected node has a bound"), Combined.Num(), All.Num());
	TestComponentMatchesStandalone(*this, Combined, FirstComponent);
	TestComponentMatchesStandalone(*this, Combined, SecondComponent);
	TestComponentMatchesStandalone(*this, Combined, SingleComponent);
	const FBox2D First = BoundOfNodes(Combined, FirstComponent);
	const FBox2D Second = BoundOfNodes(Combined, SecondComponent);
	const FBox2D Third = BoundOfNodes(Combined, SingleComponent);
	TestTrue(
		TEXT("components are stacked top to bottom in reading order"),
		First.Max.Y <= Second.Min.Y && Second.Max.Y <= Third.Min.Y
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSupportedAssetClassesTest,
	"Project.Unit Tests.GraphFormatter.Commands.SupportedAssetClasses",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FSupportedAssetClassesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestTrue(TEXT("a Blueprint is supported"), FFormatter::IsAssetSupported(GetDefault<UBlueprint>()));
	TestTrue(TEXT("a Behavior Tree is supported"), FFormatter::IsAssetSupported(GetDefault<UBehaviorTree>()));
	TestTrue(TEXT("a Material is supported"), FFormatter::IsAssetSupported(GetDefault<UMaterial>()));
	TestTrue(
		TEXT("the Material editor's preview copy is supported"),
		FFormatter::IsAssetSupported(GetDefault<UPreviewMaterial>())
	);
	TestFalse(TEXT("a bare graph is not a supported asset"), FFormatter::IsAssetSupported(GetDefault<UEdGraph>()));
	TestFalse(TEXT("no object is not supported"), FFormatter::IsAssetSupported(nullptr));
	return true;
}
} // namespace GraphFormatter::GenericLayoutTests

#endif
