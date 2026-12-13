/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "PriorityPositioningStrategy.h"
#include "EvenlyPlaceStrategy.h"
#include "FormatterGraph.h"

namespace
{
enum class EPrioritySlotFit : uint8
{
	Fits,
	Overlaps,
};

struct FPrioritySlot
{
	EPrioritySlotFit Fit = EPrioritySlotFit::Fits;
	float Y = 0.0f;
	float Barycenter = 0.0f;
};

struct FPriorityNeighbours
{
	const FFormatterNode* Previous = nullptr;
	const FFormatterNode* Next = nullptr;
};

[[nodiscard]]
FPriorityNeighbours FindPriorityNeighbours(const TArray<FFormatterNode*>& Slots, const int32 Index)
{
	FPriorityNeighbours Result;
	if (Slots.IsValidIndex(Index - 1)) { Result.Previous = Slots[Index - 1]; }
	if (Slots.IsValidIndex(Index + 1)) { Result.Next = Slots[Index + 1]; }
	return Result;
}

[[nodiscard]]
FPrioritySlot FitPriorityNodeInSlot(
	const FPriorityNeighbours& Neighbours, const FFormatterNode& Node, const float Barycenter, const float NodeGap
)
{
	const FFormatterNode* Previous = Neighbours.Previous;
	const FFormatterNode* Next = Neighbours.Next;
	if (Previous == nullptr && Next == nullptr) { return { EPrioritySlotFit::Fits, Barycenter, Barycenter }; }
	const float MostDown = Next != nullptr ? Next->GetPosition().Y - Node.Size.Y - NodeGap : 0.0f;
	const float MostUp = Previous != nullptr ? Previous->GetPosition().Y + Previous->Size.Y + NodeGap : 0.0f;
	if (Previous == nullptr) { return { EPrioritySlotFit::Fits, FMath::Min(Barycenter, MostDown), Barycenter }; }
	if (Next == nullptr) { return { EPrioritySlotFit::Fits, FMath::Max(MostUp, Barycenter), Barycenter }; }
	if (MostDown < MostUp)
	{
		const float Overlap = MostUp - MostDown;
		return { EPrioritySlotFit::Overlaps, Overlap, MostDown + Overlap / 2.0f };
	}
	return { EPrioritySlotFit::Fits, FMath::Clamp(Barycenter, MostUp, MostDown), Barycenter };
}
} // namespace

static FBox2D PlaceNodeInLayer(TArray<FFormatterNode*>& Layer)
{
	FBox2D Bound(ForceInit);
	FVector2D Position = FVector2D(0, 0);
	for (auto Node : Layer)
	{
		Node->SetPosition(Position);
		if (Bound.bIsValid) { Bound += FBox2D(Position, Position + Node->Size); }
		else
		{
			Bound = FBox2D(Position, Position + Node->Size);
		}
		Position.Y += Node->Size.Y;
	}
	return Bound;
}

static bool GetBarycenter(FFormatterNode* Node, EEdGraphPinDirection Direction, float& Barycenter)
{
	float ToLayerYSum = 0.0f;
	float SelfYSum = 0.0f;
	const auto& Edges = Direction == EGPD_Output ? Node->OutEdges : Node->InEdges;
	if (Edges.Num() == 0)
	{
		Barycenter = Node->GetPosition().Y;
		return false;
	}
	for (auto Edge : Edges)
	{
		const auto LinkedToNode = Edge->To->OwningNode;
		const auto LinkedToPosition = LinkedToNode->GetPosition() + Edge->To->NodeOffset;
		ToLayerYSum += LinkedToPosition.Y;
		SelfYSum += Edge->From->NodeOffset.Y;
	}
	const float ToAverage = ToLayerYSum / Edges.Num();
	const float FromAverage = SelfYSum / Edges.Num();
	Barycenter = ToAverage - FromAverage;
	return true;
}

static void ShiftInLayer(TArray<FFormatterNode*> Slots, int32 Index, float Distance)
{
	for (int32 i = 0; i < Index; i++)
	{
		auto Node = Slots[i];
		if (Node != nullptr) { Node->SetPosition(Node->GetPosition() - FVector2D(0, Distance)); }
	}
	for (int32 i = Index + 1; i < Slots.Num(); i++)
	{
		auto Node = Slots[i];
		if (Node != nullptr) { Node->SetPosition(Node->GetPosition() + FVector2D(0, Distance)); }
	}
}

static void PlacePriorityLayer(
	const TArray<FFormatterNode*>& CurrentLayer, EEdGraphPinDirection Direction, const FBox2D& LayerBound, const float NodeGap
)
{
	TArray<FFormatterNode*> Slots;
	Slots.SetNumZeroed(CurrentLayer.Num());
	TArray<FFormatterNode*> PriorityList = CurrentLayer;
	for (auto Node : CurrentLayer)
	{
		Node->PositioningPriority = Node->CalcPriority(Direction);
	}
	PriorityList.Sort([](const FFormatterNode& A, const FFormatterNode& B)
					  { return A.PositioningPriority > B.PositioningPriority; });
	for (auto Node : PriorityList)
	{
		float Barycenter;
		const bool IsConnected = GetBarycenter(Node, Direction, Barycenter);
		FVector2D Position = IsConnected ? LayerBound.Min : LayerBound.Max - FVector2D(Node->Size.X, 0);
		const int32 Index = CurrentLayer.Find(Node);
		const FPrioritySlot Slot = FitPriorityNodeInSlot(FindPriorityNeighbours(Slots, Index), *Node, Barycenter, NodeGap);
		if (Slot.Fit == EPrioritySlotFit::Fits) { Position.Y = Slot.Y; }
		else
		{
			ShiftInLayer(Slots, Index, Slot.Y / 2.0f);
			Position.Y = Slot.Barycenter;
		}
		Slots[Index] = Node;
		Node->SetPosition(Position);
	}
}

static void PositioningSweep(
	TArray<TArray<FFormatterNode*>>& InLayeredNodes,
	EEdGraphPinDirection Direction,
	const TArray<FBox2D>& LayersBound,
	const float NodeGap
)
{
	const int32 StartIndex = Direction == EGPD_Input ? 1 : InLayeredNodes.Num() - 2;
	const int32 EndIndex = Direction == EGPD_Input ? InLayeredNodes.Num() : -1;
	const int32 Step = Direction == EGPD_Input ? 1 : -1;
	for (int32 i = StartIndex; i != EndIndex; i += Step)
	{
		PlacePriorityLayer(InLayeredNodes[i], Direction, LayersBound[i], NodeGap);
	}
}

FPriorityPositioningStrategy::FPriorityPositioningStrategy(
	TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterLayoutSettings& Settings
)
	: IPositioningStrategy(InLayeredNodes)
{
	if (InLayeredNodes.Num() < 2)
	{
		FEvenlyPlaceStrategy LeftToRightPositioningStrategy(InLayeredNodes, Settings);
		TotalBound = LeftToRightPositioningStrategy.GetTotalBound();
		return;
	}
	FFormatterNode* FirstNode = FindFirstNode(InLayeredNodes);
	if (FirstNode == nullptr) { return; }
	const FVector2D OldPosition = FirstNode->GetPosition();
	const FVector2D LayerGap = Settings.LayerGap(EFormatterLayoutDirection::Horizontal, EFormatterGraphKind::Ordinary);
	const auto LayersBound = FFormatterGraph::CalculateLayersBound(InLayeredNodes, LayerGap);
	for (auto& Layer : InLayeredNodes)
	{
		PlaceNodeInLayer(Layer);
	}
	const float NodeGap = Settings.VerticalSpacing;
	PositioningSweep(InLayeredNodes, EGPD_Input, LayersBound, NodeGap);
	PositioningSweep(InLayeredNodes, EGPD_Output, LayersBound, NodeGap);
	PositioningSweep(InLayeredNodes, EGPD_Input, LayersBound, NodeGap);
	TotalBound = ShiftLayersAndBound(InLayeredNodes, OldPosition - FirstNode->GetPosition());
}
