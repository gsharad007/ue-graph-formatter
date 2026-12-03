/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "K2/K2LayoutCore.h"
#include "Math/UnrealMathUtility.h"

/**
 * Synthetic snapshots and geometry queries shared by the document-rule spec and unit tests.
 * Settings mirror what the adapter resolves for the project style: a 128-unit major cell,
 * 16-unit snap, one-cell spacing and clearance, and a four-cell subsection gutter.
 */
namespace GraphFormatter::K2Layout::DocumentRulesTests
{
inline constexpr double Cell = 128.0;
inline constexpr double Microgrid = 16.0;
inline constexpr double Tolerance = 0.001;

struct FBounds
{
	double Left{ DBL_MAX };
	double Top{ DBL_MAX };
	double Right{ -DBL_MAX };
	double Bottom{ -DBL_MAX };

	void Expand(const FBounds& Other)
	{
		Left = FMath::Min(Left, Other.Left);
		Top = FMath::Min(Top, Other.Top);
		Right = FMath::Max(Right, Other.Right);
		Bottom = FMath::Max(Bottom, Other.Bottom);
	}

	[[nodiscard]]
	bool IsValid() const
	{ return Left <= Right && Top <= Bottom; }
};

[[nodiscard]]
inline FLayoutSettings MakeDocumentSettings()
{
	FLayoutSettings Settings;
	Settings.LayoutMode = ELayoutMode::Reflow;
	Settings.GridPolicy = EGridPolicy::HybridExecution;
	Settings.GridSize = FVector2D{ 16.0, 16.0 };
	Settings.LayoutCellSize = Cell;
	Settings.HorizontalSpacing = Cell;
	Settings.VerticalSpacing = Cell;
	Settings.BranchSpacing = Cell;
	Settings.PureNodeHorizontalSpacing = Cell;
	Settings.PureNodeVerticalSpacing = Cell;
	Settings.CollisionClearance = Cell;
	Settings.ComponentSpacing = FVector2D{ 4.0 * Cell, 4.0 * Cell };
	Settings.bOrderSubsectionsByLifecycle = true;
	Settings.bAlignSubsectionBoundsToCell = true;
	Settings.bStackInputsFromConsumerTop = true;
	Settings.BranchSliceGapCells = 4;
	Settings.bColumnEdgeRouteWaypoints = true;
	Settings.bShiftSubsectionsForDataFlow = true;
	return Settings;
}

[[nodiscard]]
inline FPortSnapshot MakePort(
	const TCHAR* Key, const EPortDirection Direction, const EPortKind Kind, const double OffsetY, const int32 SemanticOrder
)
{
	FPortSnapshot Port;
	Port.Key = FPortKey{ FString{ Key } };
	Port.Direction = Direction;
	Port.Kind = Kind;
	Port.Offset = FVector2D{ Direction == EPortDirection::Input ? 0.0 : 1.0, OffsetY };
	Port.SemanticOrder = SemanticOrder;
	Port.bPreferredExecutionPort = Kind == EPortKind::Execution && SemanticOrder == 0;
	return Port;
}

/** An event-like root: no execution input, one or more ordered execution outputs. */
[[nodiscard]]
inline FNodeSnapshot MakeRoot(
	const TCHAR* Key,
	const int32 Priority,
	const FVector2D AuthoredPosition,
	const int32 ExecOutputs = 1,
	const FVector2D Size = FVector2D{ 192.0, 96.0 }
)
{
	FNodeSnapshot Node;
	Node.Key = FNodeKey{ FString{ Key } };
	Node.Size = Size;
	Node.SubsectionPriority = Priority;
	Node.EntryName = Key;
	Node.OriginalPosition = AuthoredPosition;
	Node.bHasOriginalPosition = true;
	for (int32 Index = 0; Index < ExecOutputs; ++Index)
	{
		Node.Ports.Add(MakePort(
			*FString::Printf(TEXT("Then%d"), Index), EPortDirection::Output, EPortKind::Execution, 40.0 + 24.0 * Index, Index
		));
	}
	return Node;
}

/** An impure statement: one execution input, ExecOutputs ordered outputs, and DataInputs data pins. */
[[nodiscard]]
inline FNodeSnapshot MakeStatement(
	const TCHAR* Key,
	const FVector2D AuthoredPosition,
	const FVector2D Size = FVector2D{ 224.0, 112.0 },
	const int32 ExecOutputs = 1,
	const int32 DataInputs = 0
)
{
	FNodeSnapshot Node;
	Node.Key = FNodeKey{ FString{ Key } };
	Node.Size = Size;
	Node.OriginalPosition = AuthoredPosition;
	Node.bHasOriginalPosition = true;
	Node.Ports.Add(MakePort(TEXT("Exec"), EPortDirection::Input, EPortKind::Execution, 28.0, 0));
	for (int32 Index = 0; Index < ExecOutputs; ++Index)
	{
		Node.Ports.Add(MakePort(
			*FString::Printf(TEXT("Then%d"), Index), EPortDirection::Output, EPortKind::Execution, 28.0 + 24.0 * Index, Index
		));
	}
	for (int32 Index = 0; Index < DataInputs; ++Index)
	{
		Node.Ports.Add(MakePort(
			*FString::Printf(TEXT("In%d"), Index), EPortDirection::Input, EPortKind::Data, 52.0 + 24.0 * Index, Index + 1
		));
	}
	return Node;
}

/** A pure provider with one output and DataInputs data pins. */
[[nodiscard]]
inline FNodeSnapshot MakeProvider(
	const TCHAR* Key, const FVector2D AuthoredPosition, const FVector2D Size = FVector2D{ 160.0, 64.0 }, const int32 DataInputs = 0
)
{
	FNodeSnapshot Node;
	Node.Key = FNodeKey{ FString{ Key } };
	Node.Size = Size;
	Node.bIsPure = true;
	Node.OriginalPosition = AuthoredPosition;
	Node.bHasOriginalPosition = true;
	Node.Ports.Add(MakePort(TEXT("Out"), EPortDirection::Output, EPortKind::Data, 24.0, 0));
	for (int32 Index = 0; Index < DataInputs; ++Index)
	{
		Node.Ports.Add(MakePort(
			*FString::Printf(TEXT("In%d"), Index), EPortDirection::Input, EPortKind::Data, 24.0 + 24.0 * Index, Index
		));
	}
	return Node;
}

/** A statement whose "Value" data output, like a function's return value, feeds other nodes. */
[[nodiscard]]
inline FNodeSnapshot MakeProducer(
	const TCHAR* Key,
	const FVector2D AuthoredPosition,
	const FVector2D Size = FVector2D{ 224.0, 112.0 },
	const int32 DataInputs = 0
)
{
	FNodeSnapshot Node = MakeStatement(Key, AuthoredPosition, Size, 1, DataInputs);
	Node.Ports.Add(MakePort(TEXT("Value"), EPortDirection::Output, EPortKind::Data, 76.0, 1));
	return Node;
}

inline void AddExec(FGraphSnapshot& Snapshot, const TCHAR* Source, const int32 SourceOutput, const TCHAR* Target)
{
	FExecutionEdgeSnapshot Edge;
	Edge.Key = FEdgeKey{ FString::Printf(TEXT("%s.Then%d->%s"), Source, SourceOutput, Target) };
	Edge.Source = FPortReference{ FNodeKey{ FString{ Source } }, FPortKey{ FString::Printf(TEXT("Then%d"), SourceOutput) } };
	Edge.Target = FPortReference{ FNodeKey{ FString{ Target } }, FPortKey{ FString{ TEXT("Exec") } } };
	Edge.BranchOrder = SourceOutput;
	Edge.bPreferredAlignment = SourceOutput == 0;
	Snapshot.ExecutionEdges.Add(MoveTemp(Edge));
}

inline void AddData(FGraphSnapshot& Snapshot, const TCHAR* Source, const TCHAR* Target, const int32 TargetInput)
{
	FDataEdgeSnapshot Edge;
	Edge.Key = FEdgeKey{ FString::Printf(TEXT("%s.Out->%s.In%d"), Source, Target, TargetInput) };
	Edge.Source = FPortReference{ FNodeKey{ FString{ Source } }, FPortKey{ FString{ TEXT("Out") } } };
	Edge.Target = FPortReference{ FNodeKey{ FString{ Target } }, FPortKey{ FString::Printf(TEXT("In%d"), TargetInput) } };
	Snapshot.DataEdges.Add(MoveTemp(Edge));
}

inline void AddValue(FGraphSnapshot& Snapshot, const TCHAR* Source, const TCHAR* Target, const int32 TargetInput)
{
	FDataEdgeSnapshot Edge;
	Edge.Key = FEdgeKey{ FString::Printf(TEXT("%s.Value->%s.In%d"), Source, Target, TargetInput) };
	Edge.Source = FPortReference{ FNodeKey{ FString{ Source } }, FPortKey{ FString{ TEXT("Value") } } };
	Edge.Target = FPortReference{ FNodeKey{ FString{ Target } }, FPortKey{ FString::Printf(TEXT("In%d"), TargetInput) } };
	Snapshot.DataEdges.Add(MoveTemp(Edge));
}

[[nodiscard]]
inline const FPlannedNodePosition* FindNode(const FLayoutPlan& Plan, const TCHAR* Key)
{
	return Plan.Nodes.FindByPredicate([Key](const FPlannedNodePosition& Node)
									  { return Node.Node.Value.Equals(Key, ESearchCase::CaseSensitive); });
}

[[nodiscard]]
inline const FNodeSnapshot* FindSnapshot(const FGraphSnapshot& Snapshot, const FString& Key)
{
	return Snapshot.Nodes.FindByPredicate([&Key](const FNodeSnapshot& Node)
										  { return Node.Key.Value.Equals(Key, ESearchCase::CaseSensitive); });
}

[[nodiscard]]
inline FBounds NodeBounds(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan, const TCHAR* Key)
{
	const FPlannedNodePosition* Planned = FindNode(Plan, Key);
	const FNodeSnapshot* Source = FindSnapshot(Snapshot, FString{ Key });
	if (Planned == nullptr || Source == nullptr) { return FBounds{}; }
	return FBounds{
		Planned->Position.X,
		Planned->Position.Y,
		Planned->Position.X + Source->Size.X,
		Planned->Position.Y + Source->Size.Y,
	};
}

[[nodiscard]]
inline FBounds UnionBounds(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan, std::initializer_list<const TCHAR*> Keys)
{
	FBounds Result;
	for (const TCHAR* Key : Keys)
	{
		Result.Expand(NodeBounds(Snapshot, Plan, Key));
	}
	return Result;
}

/** Complete node bounds of each planned component, in component-index order. */
[[nodiscard]]
inline TArray<FBounds> ComponentBounds(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan)
{
	TArray<FBounds> Result;
	for (const FPlannedNodePosition& Planned : Plan.Nodes)
	{
		const FNodeSnapshot* Source = FindSnapshot(Snapshot, Planned.Node.Value);
		if (Source == nullptr || Planned.ComponentIndex == INDEX_NONE) { continue; }
		if (Result.Num() <= Planned.ComponentIndex) { Result.SetNum(Planned.ComponentIndex + 1); }
		Result[Planned.ComponentIndex].Expand(
			FBounds{
				Planned.Position.X,
				Planned.Position.Y,
				Planned.Position.X + Source->Size.X,
				Planned.Position.Y + Source->Size.Y,
			}
		);
	}
	return Result;
}

[[nodiscard]]
inline bool IsOnGrid(const double Value, const double Grid = Cell)
{ return FMath::IsNearlyEqual(Value / Grid, FMath::RoundToDouble(Value / Grid), Tolerance); }

[[nodiscard]]
inline bool NearlyEqual(const double A, const double B)
{ return FMath::IsNearlyEqual(A, B, Tolerance); }

[[nodiscard]]
inline double PortY(const FNodeSnapshot& Node, const TCHAR* Port)
{
	const FPortSnapshot* Found =
		Node.Ports.FindByPredicate([Port](const FPortSnapshot& Candidate) { return Candidate.Key.Value.Equals(Port); });
	return Found != nullptr ? Found->Offset.Y : 0.0;
}

[[nodiscard]]
inline bool IsPureProvider(const FGraphSnapshot& Snapshot, const FString& Key)
{
	const FNodeSnapshot* Node = FindSnapshot(Snapshot, Key);
	return Node != nullptr && Node->bIsPure;
}

/** First grid line at least one microgrid below Bottom, measured from a grid-aligned origin. */
[[nodiscard]]
inline double NextGridLineBelow(const double Bottom)
{ return FMath::CeilToDouble((Bottom + Microgrid) / Cell) * Cell; }

/**
 * Every pin-aligned (horizontal) wire whose straight run passes through the interior of an
 * unrelated node. This is the dominant wire-under-node pattern the adapter's physical gate
 * rejects, measured on plan geometry: a straight Kismet wire renders as its straight segment.
 * Input wires from pure providers are exempt, as in the gate: rule 6 stacks inputs below their
 * consumer, so their wires cross nodes by design.
 */
[[nodiscard]]
inline TArray<FString> StraightWiresThroughNodes(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan)
{
	TArray<FString> Hits;
	const auto CheckWire =
		[&Snapshot, &Plan, &Hits](const FString& EdgeKey, const FPortReference& Source, const FPortReference& Target)
	{
		const FNodeSnapshot* SourceNode = FindSnapshot(Snapshot, Source.Node.Value);
		const FNodeSnapshot* TargetNode = FindSnapshot(Snapshot, Target.Node.Value);
		const FPlannedNodePosition* SourcePlan = FindNode(Plan, *Source.Node.Value);
		const FPlannedNodePosition* TargetPlan = FindNode(Plan, *Target.Node.Value);
		if (SourceNode == nullptr || TargetNode == nullptr || SourcePlan == nullptr || TargetPlan == nullptr)
		{
			return;
		}
		const double SourceY = SourcePlan->Position.Y + PortY(*SourceNode, *Source.Port.Value);
		const double TargetY = TargetPlan->Position.Y + PortY(*TargetNode, *Target.Port.Value);
		if (!NearlyEqual(SourceY, TargetY)) { return; }
		const double Left = SourcePlan->Position.X + SourceNode->Size.X;
		const double Right = TargetPlan->Position.X;
		for (const FNodeSnapshot& Other : Snapshot.Nodes)
		{
			if (Other.Key == SourceNode->Key || Other.Key == TargetNode->Key) { continue; }
			const FBounds Box = NodeBounds(Snapshot, Plan, *Other.Key.Value);
			if (Box.Left < Right - Tolerance && Box.Right > Left + Tolerance && Box.Top < SourceY - Tolerance
				&& Box.Bottom > SourceY + Tolerance)
			{
				Hits.Add(FString::Printf(TEXT("%s under %s"), *EdgeKey, *Other.Key.Value));
			}
		}
	};
	for (const FExecutionEdgeSnapshot& Edge : Snapshot.ExecutionEdges)
	{
		CheckWire(Edge.Key.Value, Edge.Source, Edge.Target);
	}
	for (const FDataEdgeSnapshot& Edge : Snapshot.DataEdges)
	{
		if (IsPureProvider(Snapshot, Edge.Source.Node.Value)) { continue; }
		CheckWire(Edge.Key.Value, Edge.Source, Edge.Target);
	}
	return Hits;
}

/** Re-runs the plan with its own output as the authored layout, as the adapter's fixed-point loop does. */
[[nodiscard]]
inline FGraphSnapshot WithPlanAsAuthored(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan)
{
	FGraphSnapshot Result = Snapshot;
	for (FNodeSnapshot& Node : Result.Nodes)
	{
		const FPlannedNodePosition* Planned = FindNode(Plan, *Node.Key.Value);
		if (Planned == nullptr) { continue; }
		Node.OriginalPosition = Planned->Position;
		Node.bHasOriginalPosition = true;
	}
	return Result;
}

// ---- Scenarios -----------------------------------------------------------------------------

/** R1: BeginPlay -> A -> Branch; Branch.True -> T; Branch.False -> F. */
[[nodiscard]]
inline FGraphSnapshot MakeStraightSpineScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 300.0, 900.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 100.0, 100.0 }, FVector2D{ 256.0, 144.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Branch"), FVector2D{ 900.0, 500.0 }, FVector2D{ 176.0, 96.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("T"), FVector2D{ 600.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("F"), FVector2D{ 1400.0, -300.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("A"));
	AddExec(Snapshot, TEXT("A"), 0, TEXT("Branch"));
	AddExec(Snapshot, TEXT("Branch"), 0, TEXT("T"));
	AddExec(Snapshot, TEXT("Branch"), 1, TEXT("F"));
	return Snapshot;
}

/** R2: four one-statement subsections authored in reverse lifecycle order, plus a second custom event. */
[[nodiscard]]
inline FGraphSnapshot MakeLifecycleScenario()
{
	FGraphSnapshot Snapshot;
	const auto AddSubsection = [&Snapshot](const TCHAR* Root, const TCHAR* Body, const int32 Priority, const double AuthoredY)
	{
		Snapshot.Nodes.Add(MakeRoot(Root, Priority, FVector2D{ 0.0, AuthoredY }));
		Snapshot.Nodes.Add(MakeStatement(Body, FVector2D{ 400.0, AuthoredY }));
		AddExec(Snapshot, Root, 0, Body);
	};
	AddSubsection(TEXT("EndPlay"), TEXT("EndBody"), EntryPointPriority::End, 0.0);
	AddSubsection(TEXT("CustomB"), TEXT("CustomBBody"), EntryPointPriority::Event, 600.0);
	AddSubsection(TEXT("Tick"), TEXT("TickBody"), EntryPointPriority::Tick, 1200.0);
	AddSubsection(TEXT("CustomA"), TEXT("CustomABody"), EntryPointPriority::Event, 1800.0);
	AddSubsection(TEXT("BeginPlay"), TEXT("BeginBody"), EntryPointPriority::BeginPlay, 2400.0);
	return Snapshot;
}

/**
 * R6: BeginPlay -> Call(Self, ValueA, ValueB). ValueA has its own pure input ValueA2. The widest
 * provider is deliberately not the first, so a shared left edge is observable.
 */
[[nodiscard]]
inline FGraphSnapshot MakeInputStackScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Call"), FVector2D{ 500.0, 0.0 }, FVector2D{ 256.0, 160.0 }, 1, 3));
	Snapshot.Nodes.Add(MakeProvider(TEXT("GetSelf"), FVector2D{ 300.0, 300.0 }, FVector2D{ 144.0, 64.0 }));
	Snapshot.Nodes.Add(MakeProvider(TEXT("ValueA"), FVector2D{ 300.0, -300.0 }, FVector2D{ 240.0, 80.0 }, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("ValueA2"), FVector2D{ 100.0, -300.0 }, FVector2D{ 128.0, 64.0 }));
	Snapshot.Nodes.Add(MakeProvider(TEXT("ValueB"), FVector2D{ 300.0, -100.0 }, FVector2D{ 112.0, 48.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Call"));
	AddData(Snapshot, TEXT("GetSelf"), TEXT("Call"), 0);
	AddData(Snapshot, TEXT("ValueA"), TEXT("Call"), 1);
	AddData(Snapshot, TEXT("ValueB"), TEXT("Call"), 2);
	AddData(Snapshot, TEXT("ValueA2"), TEXT("ValueA"), 0);
	return Snapshot;
}

/**
 * R6 row packing: Call (256 wide) reads four 64-wide inputs. Three fit one row a microgrid apart;
 * the fourth does not fit the rest of the row and starts the next grid line.
 */
[[nodiscard]]
inline FGraphSnapshot MakeRowPackingScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Call"), FVector2D{ 500.0, 0.0 }, FVector2D{ 256.0, 160.0 }, 1, 4));
	const TCHAR* const Inputs[] = { TEXT("P0"), TEXT("P1"), TEXT("P2"), TEXT("P3") };
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Snapshot.Nodes.Add(MakeProvider(Inputs[Index], FVector2D{ 300.0, 400.0 - 100.0 * Index }, FVector2D{ 64.0, 48.0 }));
		AddData(Snapshot, Inputs[Index], TEXT("Call"), Index);
	}
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Call"));
	return Snapshot;
}

/** R6 slice width: Call's only input is wider than Call, so the next column must clear the input. */
[[nodiscard]]
inline FGraphSnapshot MakeWideInputScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Call"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Next"), FVector2D{ 800.0, 0.0 }));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Wide"), FVector2D{ 200.0, 300.0 }, FVector2D{ 400.0, 64.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Call"));
	AddExec(Snapshot, TEXT("Call"), 0, TEXT("Next"));
	AddData(Snapshot, TEXT("Wide"), TEXT("Call"), 0);
	return Snapshot;
}

/** R6 shared input: Shared feeds Early's second input and Late's first input. */
[[nodiscard]]
inline FGraphSnapshot MakeSharedInputScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Early"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Late"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Shared"), FVector2D{ 700.0, 300.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Early"));
	AddExec(Snapshot, TEXT("Early"), 0, TEXT("Late"));
	AddData(Snapshot, TEXT("Shared"), TEXT("Early"), 1);
	AddData(Snapshot, TEXT("Shared"), TEXT("Late"), 0);
	return Snapshot;
}

/**
 * Light feeds only inputs: AReadLate (read by Late) and ZReadEarly (read by Early). The later reader's
 * input has the smaller key, so ownership by key alone would stack Light under Late
 * (BPC_SoftRevealSource, GetComponentByClass).
 */
[[nodiscard]]
inline FGraphSnapshot MakeInputOnlySharedScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Early"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Late"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("AReadLate"), FVector2D{ 900.0, 300.0 }, FVector2D{ 160.0, 64.0 }, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("ZReadEarly"), FVector2D{ 400.0, 300.0 }, FVector2D{ 160.0, 64.0 }, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Light"), FVector2D{ 1200.0, 600.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Early"));
	AddExec(Snapshot, TEXT("Early"), 0, TEXT("Late"));
	AddData(Snapshot, TEXT("ZReadEarly"), TEXT("Early"), 0);
	AddData(Snapshot, TEXT("AReadLate"), TEXT("Late"), 0);
	AddData(Snapshot, TEXT("Light"), TEXT("ZReadEarly"), 0);
	AddData(Snapshot, TEXT("Light"), TEXT("AReadLate"), 0);
	return Snapshot;
}

/**
 * Else-if chain (BP_GYM_AnalogicInteraction_Lever_3.OnStopInteraction): B1..B3 continue through
 * `else` (pin 1, the spine: it reaches the most nodes); each `then` (pin 0, above) goes to a short
 * arm S1..S3. The chain BeginPlay, A, B1, B2, B3, End must stay one straight line.
 */
[[nodiscard]]
inline FGraphSnapshot MakeElseIfChainScenario(const bool bArmsMergeIntoKnots = false)
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 300.0, 0.0 }, FVector2D{ 224.0, 216.0 }));
	const TCHAR* Branches[] = { TEXT("B1"), TEXT("B2"), TEXT("B3") };
	const TCHAR* Arms[] = { TEXT("S1"), TEXT("S2"), TEXT("S3") };
	for (int32 Index = 0; Index < 3; ++Index)
	{
		FNodeSnapshot Branch = MakeStatement(
			Branches[Index], FVector2D{ 600.0 + 300.0 * Index, 40.0 * Index }, FVector2D{ 180.0, 94.0 }, 2, 1
		);
		for (FPortSnapshot& Port : Branch.Ports)
		{
			if (Port.Kind == EPortKind::Execution && Port.Direction == EPortDirection::Output)
			{
				Port.bPreferredExecutionPort = Port.SemanticOrder == 1;
			}
		}
		Snapshot.Nodes.Add(MoveTemp(Branch));
		Snapshot.Nodes.Add(MakeStatement(Arms[Index], FVector2D{ 900.0 + 300.0 * Index, -100.0 }, FVector2D{ 176.0, 82.0 }));
	}
	Snapshot.Nodes.Add(MakeStatement(TEXT("End"), FVector2D{ 1600.0, 100.0 }, FVector2D{ 176.0, 82.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("A"));
	AddExec(Snapshot, TEXT("A"), 0, TEXT("B1"));
	for (int32 Index = 0; Index < 3; ++Index)
	{
		AddExec(Snapshot, Branches[Index], 0, Arms[Index]);
		AddExec(Snapshot, Branches[Index], 1, Index + 1 < 3 ? Branches[Index + 1] : TEXT("End"));
	}
	for (FExecutionEdgeSnapshot& Edge : Snapshot.ExecutionEdges)
	{
		const bool bFromBranch = Edge.Source.Node.Value.StartsWith(TEXT("B"))
							  && Edge.Source.Node.Value != TEXT("BeginPlay");
		if (bFromBranch) { Edge.bPreferredAlignment = Edge.Source.Port.Value == TEXT("Then1"); }
	}
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const FString Condition = FString::Printf(TEXT("C%d"), Index + 1);
		Snapshot.Nodes.Add(MakeProvider(*Condition, FVector2D{ 600.0 + 300.0 * Index, 200.0 }));
		AddData(Snapshot, *Condition, Branches[Index], 0);
	}
	if (bArmsMergeIntoKnots)
	{
		// Authored exec reroutes reach the core as ordinary one-in, one-out nodes.
		for (const TCHAR* Knot : { TEXT("K12"), TEXT("K11") })
		{
			FNodeSnapshot Node;
			Node.Key = FNodeKey{ FString{ Knot } };
			Node.Size = FVector2D{ 42.0, 24.0 };
			Node.OriginalPosition = FVector2D{ 1500.0, -200.0 };
			Node.bHasOriginalPosition = true;
			Node.Ports.Add(MakePort(TEXT("Exec"), EPortDirection::Input, EPortKind::Execution, 12.0, 0));
			Node.Ports.Add(MakePort(TEXT("Then0"), EPortDirection::Output, EPortKind::Execution, 12.0, 0));
			Snapshot.Nodes.Add(MoveTemp(Node));
		}
		AddExec(Snapshot, TEXT("S1"), 0, TEXT("K12"));
		AddExec(Snapshot, TEXT("S2"), 0, TEXT("K12"));
		AddExec(Snapshot, TEXT("K12"), 0, TEXT("K11"));
		AddExec(Snapshot, TEXT("S3"), 0, TEXT("K11"));
	}
	return Snapshot;
}

/**
 * The exact execution shape of BP_GYM_AnalogicInteraction_Lever_3.OnStopInteraction: Event, Rotate
 * (Target input above), five Branches chained through `else`; S1 and S2 merge into knot K12, K12 and
 * S3 into K11 (dead end), S4 ends, B5 splits into S5 (`then`) and S6 (`else`).
 */
[[nodiscard]]
inline FGraphSnapshot MakeLeverChainScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(
		MakeRoot(TEXT("Event"), EntryPointPriority::BeginPlay, FVector2D{ 208.0, 3584.0 }, 1, FVector2D{ 172.0, 77.0 })
	);
	FNodeSnapshot Rotate = MakeStatement(TEXT("Rotate"), FVector2D{ 1072.0, 3584.0 }, FVector2D{ 221.0, 216.0 }, 1, 1);
	for (FPortSnapshot& Port : Rotate.Ports)
	{
		Port.bSelfTarget = Port.Kind == EPortKind::Data;
	}
	Snapshot.Nodes.Add(MoveTemp(Rotate));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Axis"), FVector2D{ 1072.0, 3500.0 }));
	AddData(Snapshot, TEXT("Axis"), TEXT("Rotate"), 0);
	const TCHAR* Branches[] = { TEXT("B1"), TEXT("B2"), TEXT("B3"), TEXT("B4"), TEXT("B5") };
	const FVector2D BranchAt[] = {
		{ 1424.0, 3600.0 },
        { 1712.0, 3728.0 },
        { 2272.0, 3952.0 },
        { 2528.0, 4048.0 },
        { 3168.0, 4352.0 }
	};
	const TCHAR* Arms[] = { TEXT("S1"), TEXT("S2"), TEXT("S3"), TEXT("S4"), TEXT("S5"), TEXT("S6") };
	const FVector2D ArmAt[] = {
		{ 1664.0, 3552.0 },
        { 1968.0, 3744.0 },
        { 2528.0, 3824.0 },
		{ 2768.0, 4016.0 },
        { 3488.0, 4112.0 },
        { 3504.0, 4400.0 }
	};
	for (int32 Index = 0; Index < 5; ++Index)
	{
		FNodeSnapshot Branch = MakeStatement(Branches[Index], BranchAt[Index], FVector2D{ 180.0, 94.0 }, 2, 1);
		for (FPortSnapshot& Port : Branch.Ports)
		{
			if (Port.Kind == EPortKind::Execution && Port.Direction == EPortDirection::Output)
			{
				Port.bPreferredExecutionPort = Port.SemanticOrder == (Index < 4 ? 1 : 0);
			}
		}
		Snapshot.Nodes.Add(MoveTemp(Branch));
		const FString Condition = FString::Printf(TEXT("C%d"), Index + 1);
		Snapshot.Nodes.Add(MakeProvider(*Condition, BranchAt[Index] + FVector2D{ 0.0, 120.0 }));
		AddData(Snapshot, *Condition, Branches[Index], 0);
	}
	for (int32 Index = 0; Index < 6; ++Index)
	{
		Snapshot.Nodes.Add(MakeStatement(Arms[Index], ArmAt[Index], FVector2D{ 175.0, 82.0 }));
	}
	const FVector2D KnotAt[] = {
		{ 2240.0, 3584.0 },
        { 2816.0, 3728.0 }
	};
	const TCHAR* Knots[] = { TEXT("K12"), TEXT("K11") };
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FNodeSnapshot Node;
		Node.Key = FNodeKey{ FString{ Knots[Index] } };
		Node.Size = FVector2D{ 42.0, 24.0 };
		Node.OriginalPosition = KnotAt[Index];
		Node.bHasOriginalPosition = true;
		Node.Ports.Add(MakePort(TEXT("Exec"), EPortDirection::Input, EPortKind::Execution, 12.0, 0));
		Node.Ports.Add(MakePort(TEXT("Then0"), EPortDirection::Output, EPortKind::Execution, 12.0, 0));
		Snapshot.Nodes.Add(MoveTemp(Node));
	}
	AddExec(Snapshot, TEXT("Event"), 0, TEXT("Rotate"));
	AddExec(Snapshot, TEXT("Rotate"), 0, TEXT("B1"));
	for (int32 Index = 0; Index < 4; ++Index)
	{
		AddExec(Snapshot, Branches[Index], 0, Arms[Index]);
		AddExec(Snapshot, Branches[Index], 1, Branches[Index + 1]);
	}
	AddExec(Snapshot, TEXT("B5"), 0, TEXT("S5"));
	AddExec(Snapshot, TEXT("B5"), 1, TEXT("S6"));
	AddExec(Snapshot, TEXT("S1"), 0, TEXT("K12"));
	AddExec(Snapshot, TEXT("S2"), 0, TEXT("K12"));
	AddExec(Snapshot, TEXT("K12"), 0, TEXT("K11"));
	AddExec(Snapshot, TEXT("S3"), 0, TEXT("K11"));
	for (FExecutionEdgeSnapshot& Edge : Snapshot.ExecutionEdges)
	{
		const FString& Source = Edge.Source.Node.Value;
		if (Source.Len() == 2 && Source[0] == TEXT('B') && Source != TEXT("B5"))
		{
			Edge.bPreferredAlignment = Edge.Source.Port.Value == TEXT("Then1");
		}
	}
	return Snapshot;
}

/** Mesh is read directly by Late and, through Check, by Early: the earlier indirect reader wins. */
[[nodiscard]]
inline FGraphSnapshot MakeIndirectEarlierReaderScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Early"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Late"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Check"), FVector2D{ 400.0, 300.0 }, FVector2D{ 160.0, 64.0 }, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Mesh"), FVector2D{ 900.0, 300.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Early"));
	AddExec(Snapshot, TEXT("Early"), 0, TEXT("Late"));
	AddData(Snapshot, TEXT("Check"), TEXT("Early"), 0);
	AddData(Snapshot, TEXT("Mesh"), TEXT("Check"), 0);
	AddData(Snapshot, TEXT("Mesh"), TEXT("Late"), 0);
	return Snapshot;
}

/** Marks the data input Port of Node as its Target (`self`) pin. */
inline void MarkSelfTarget(FNodeSnapshot& Node, const TCHAR* Port)
{
	for (FPortSnapshot& Candidate : Node.Ports)
	{
		if (Candidate.Key.Value.Equals(Port)) { Candidate.bSelfTarget = true; }
	}
}

/**
 * Target inputs: BeginPlay -> Call -> Next. GetChild feeds the Target pin (In0) of both Call and
 * Next; Value feeds Call's second input. GetChild reads its own Target from GetComponent and an
 * ordinary input from Index; Value reads its Target from ValueOwner.
 */
[[nodiscard]]
inline FGraphSnapshot MakeTargetInputScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	FNodeSnapshot Call = MakeStatement(TEXT("Call"), FVector2D{ 500.0, 0.0 }, FVector2D{ 256.0, 160.0 }, 1, 2);
	MarkSelfTarget(Call, TEXT("In0"));
	Snapshot.Nodes.Add(MoveTemp(Call));
	FNodeSnapshot Next = MakeStatement(TEXT("Next"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1);
	MarkSelfTarget(Next, TEXT("In0"));
	Snapshot.Nodes.Add(MoveTemp(Next));
	FNodeSnapshot GetChild = MakeProvider(TEXT("GetChild"), FVector2D{ 300.0, 300.0 }, FVector2D{ 208.0, 80.0 }, 2);
	MarkSelfTarget(GetChild, TEXT("In0"));
	Snapshot.Nodes.Add(MoveTemp(GetChild));
	Snapshot.Nodes.Add(MakeProvider(TEXT("GetComponent"), FVector2D{ 100.0, 300.0 }, FVector2D{ 176.0, 64.0 }));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Index"), FVector2D{ 100.0, 500.0 }, FVector2D{ 96.0, 48.0 }));
	FNodeSnapshot Value = MakeProvider(TEXT("Value"), FVector2D{ 300.0, -200.0 }, FVector2D{ 112.0, 48.0 }, 1);
	MarkSelfTarget(Value, TEXT("In0"));
	Snapshot.Nodes.Add(MoveTemp(Value));
	Snapshot.Nodes.Add(MakeProvider(TEXT("ValueOwner"), FVector2D{ 100.0, -400.0 }, FVector2D{ 144.0, 48.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Call"));
	AddExec(Snapshot, TEXT("Call"), 0, TEXT("Next"));
	AddData(Snapshot, TEXT("GetChild"), TEXT("Call"), 0);
	AddData(Snapshot, TEXT("GetChild"), TEXT("Next"), 0);
	AddData(Snapshot, TEXT("Value"), TEXT("Call"), 1);
	AddData(Snapshot, TEXT("GetComponent"), TEXT("GetChild"), 0);
	AddData(Snapshot, TEXT("Index"), TEXT("GetChild"), 1);
	AddData(Snapshot, TEXT("ValueOwner"), TEXT("Value"), 0);
	return Snapshot;
}

/**
 * Target input on a lower branch arm: BeginPlay -> Branch; True -> T1 with an ordinary input
 * TInput; False -> F1 whose Target pin reads FTarget. FTarget must clear T1's stack.
 */
[[nodiscard]]
inline FGraphSnapshot MakeBranchTargetInputScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Branch"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 96.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("T1"), FVector2D{ 600.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	FNodeSnapshot F1 = MakeStatement(TEXT("F1"), FVector2D{ 600.0, 300.0 }, FVector2D{ 224.0, 112.0 }, 1, 1);
	MarkSelfTarget(F1, TEXT("In0"));
	Snapshot.Nodes.Add(MoveTemp(F1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("TInput"), FVector2D{ 400.0, 200.0 }, FVector2D{ 160.0, 64.0 }));
	Snapshot.Nodes.Add(MakeProvider(TEXT("FTarget"), FVector2D{ 400.0, 400.0 }, FVector2D{ 160.0, 64.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Branch"));
	AddExec(Snapshot, TEXT("Branch"), 0, TEXT("T1"));
	AddExec(Snapshot, TEXT("Branch"), 1, TEXT("F1"));
	AddData(Snapshot, TEXT("TInput"), TEXT("T1"), 0);
	AddData(Snapshot, TEXT("FTarget"), TEXT("F1"), 0);
	return Snapshot;
}

/** R7: BeginPlay -> Branch. True -> T1 -> T2 where T2 is tall; False -> F1 with a pure input.
 * Without slices, F1 only clears T1 and sits beside the tall T2.
 */
[[nodiscard]]
inline FGraphSnapshot MakeBranchSliceScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Branch"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 96.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("T1"), FVector2D{ 600.0, 0.0 }, FVector2D{ 224.0, 96.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("T2"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 448.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("F1"), FVector2D{ 600.0, 300.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("FInput"), FVector2D{ 400.0, 300.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Branch"));
	AddExec(Snapshot, TEXT("Branch"), 0, TEXT("T1"));
	AddExec(Snapshot, TEXT("T1"), 0, TEXT("T2"));
	AddExec(Snapshot, TEXT("Branch"), 1, TEXT("F1"));
	AddData(Snapshot, TEXT("FInput"), TEXT("F1"), 0);
	return Snapshot;
}

/** R7 nesting: Sequence.Then0 -> Inner branch (True -> A1, False -> A2); Sequence.Then1 -> B1. */
[[nodiscard]]
inline FGraphSnapshot MakeNestedSliceScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Sequence"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 112.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Inner"), FVector2D{ 600.0, 0.0 }, FVector2D{ 176.0, 96.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("A1"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 288.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("A2"), FVector2D{ 900.0, 400.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("B1"), FVector2D{ 600.0, 300.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Sequence"));
	AddExec(Snapshot, TEXT("Sequence"), 0, TEXT("Inner"));
	AddExec(Snapshot, TEXT("Inner"), 0, TEXT("A1"));
	AddExec(Snapshot, TEXT("Inner"), 1, TEXT("A2"));
	AddExec(Snapshot, TEXT("Sequence"), 1, TEXT("B1"));
	return Snapshot;
}

/** R7 ownership: both branches rejoin at Merge, which must stay in the primary slice. */
[[nodiscard]]
inline FGraphSnapshot MakeMergeScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Branch"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 96.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("T1"), FVector2D{ 600.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("F1"), FVector2D{ 600.0, 300.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Merge"), FVector2D{ 900.0, 0.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Branch"));
	AddExec(Snapshot, TEXT("Branch"), 0, TEXT("T1"));
	AddExec(Snapshot, TEXT("Branch"), 1, TEXT("F1"));
	AddExec(Snapshot, TEXT("T1"), 0, TEXT("Merge"));
	AddExec(Snapshot, TEXT("F1"), 0, TEXT("Merge"));
	return Snapshot;
}

/** R8: Sequence.Then0 -> A -> B -> C and Sequence.Then1 -> C, a long edge spanning A's and B's columns. */
[[nodiscard]]
inline FGraphSnapshot MakeLongEdgeScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Sequence"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 112.0 }, 2));
	Snapshot.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 600.0, 0.0 }, FVector2D{ 288.0, 112.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("B"), FVector2D{ 1000.0, 0.0 }, FVector2D{ 208.0, 112.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("C"), FVector2D{ 1400.0, 0.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Sequence"));
	AddExec(Snapshot, TEXT("Sequence"), 0, TEXT("A"));
	AddExec(Snapshot, TEXT("A"), 0, TEXT("B"));
	AddExec(Snapshot, TEXT("B"), 0, TEXT("C"));
	AddExec(Snapshot, TEXT("Sequence"), 1, TEXT("C"));
	return Snapshot;
}

/**
 * R3 data flow, modelled on a widget create/remove pair: Create (third column of the first
 * subsection) returns a value read by Close in the second subsection, whose value Use reads in
 * the third. With a shared left edge both wires would run backward.
 */
[[nodiscard]]
inline FGraphSnapshot MakeCrossSubsectionScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("CreateEvent"), EntryPointPriority::Event, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Prepare"), FVector2D{ 400.0, 0.0 }));
	Snapshot.Nodes.Add(MakeProducer(TEXT("Create"), FVector2D{ 800.0, 0.0 }));
	Snapshot.Nodes.Add(MakeRoot(TEXT("RemoveEvent"), EntryPointPriority::Event, FVector2D{ 0.0, 600.0 }));
	Snapshot.Nodes.Add(MakeProducer(TEXT("Close"), FVector2D{ 400.0, 600.0 }, FVector2D{ 224.0, 112.0 }, 1));
	Snapshot.Nodes.Add(MakeRoot(TEXT("UseEvent"), EntryPointPriority::Event, FVector2D{ 0.0, 1200.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Use"), FVector2D{ 400.0, 1200.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	AddExec(Snapshot, TEXT("CreateEvent"), 0, TEXT("Prepare"));
	AddExec(Snapshot, TEXT("Prepare"), 0, TEXT("Create"));
	AddExec(Snapshot, TEXT("RemoveEvent"), 0, TEXT("Close"));
	AddExec(Snapshot, TEXT("UseEvent"), 0, TEXT("Use"));
	AddValue(Snapshot, TEXT("Create"), TEXT("Close"), 0);
	AddValue(Snapshot, TEXT("Close"), TEXT("Use"), 0);
	return Snapshot;
}

/**
 * R3 data loop: each subsection reads in its first column and produces in its second, and
 * First.Give feeds Second.Take while Second.Give feeds First.Take. Both wires cannot run forward.
 */
[[nodiscard]]
inline FGraphSnapshot MakeSubsectionLoopScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("First"), EntryPointPriority::Event, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("First.Take"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProducer(TEXT("First.Give"), FVector2D{ 800.0, 0.0 }));
	Snapshot.Nodes.Add(MakeRoot(TEXT("Second"), EntryPointPriority::Event, FVector2D{ 0.0, 600.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Second.Take"), FVector2D{ 400.0, 600.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProducer(TEXT("Second.Give"), FVector2D{ 800.0, 600.0 }));
	AddExec(Snapshot, TEXT("First"), 0, TEXT("First.Take"));
	AddExec(Snapshot, TEXT("First.Take"), 0, TEXT("First.Give"));
	AddExec(Snapshot, TEXT("Second"), 0, TEXT("Second.Take"));
	AddExec(Snapshot, TEXT("Second.Take"), 0, TEXT("Second.Give"));
	AddValue(Snapshot, TEXT("First.Give"), TEXT("Second.Take"), 0);
	AddValue(Snapshot, TEXT("Second.Give"), TEXT("First.Take"), 0);
	return Snapshot;
}

/** R3 data flow upward: BeginPlay's statement reads a value produced on Tick. */
[[nodiscard]]
inline FGraphSnapshot MakeUpwardDataScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Read"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeRoot(TEXT("Tick"), EntryPointPriority::Tick, FVector2D{ 0.0, 600.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("Step"), FVector2D{ 400.0, 600.0 }));
	Snapshot.Nodes.Add(MakeProducer(TEXT("Produce"), FVector2D{ 800.0, 600.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("Read"));
	AddExec(Snapshot, TEXT("Tick"), 0, TEXT("Step"));
	AddExec(Snapshot, TEXT("Step"), 0, TEXT("Produce"));
	AddValue(Snapshot, TEXT("Produce"), TEXT("Read"), 0);
	return Snapshot;
}

/** Every rule at once: two subsections, providers, a branch, and a long edge. */
[[nodiscard]]
inline FGraphSnapshot MakeKitchenSinkScenario()
{
	FGraphSnapshot Snapshot = MakeBranchSliceScenario();
	const FGraphSnapshot Tick = MakeInputStackScenario();
	for (FNodeSnapshot Node : Tick.Nodes)
	{
		Node.Key.Value = TEXT("Tick.") + Node.Key.Value;
		Node.OriginalPosition.Y -= 2000.0;
		if (Node.SubsectionPriority == EntryPointPriority::BeginPlay)
		{
			Node.SubsectionPriority = EntryPointPriority::Tick;
		}
		Snapshot.Nodes.Add(MoveTemp(Node));
	}
	for (FExecutionEdgeSnapshot Edge : Tick.ExecutionEdges)
	{
		Edge.Key.Value = TEXT("Tick.") + Edge.Key.Value;
		Edge.Source.Node.Value = TEXT("Tick.") + Edge.Source.Node.Value;
		Edge.Target.Node.Value = TEXT("Tick.") + Edge.Target.Node.Value;
		Snapshot.ExecutionEdges.Add(MoveTemp(Edge));
	}
	for (FDataEdgeSnapshot Edge : Tick.DataEdges)
	{
		Edge.Key.Value = TEXT("Tick.") + Edge.Key.Value;
		Edge.Source.Node.Value = TEXT("Tick.") + Edge.Source.Node.Value;
		Edge.Target.Node.Value = TEXT("Tick.") + Edge.Target.Node.Value;
		Snapshot.DataEdges.Add(MoveTemp(Edge));
	}
	return Snapshot;
}
} // namespace GraphFormatter::K2Layout::DocumentRulesTests

#endif
