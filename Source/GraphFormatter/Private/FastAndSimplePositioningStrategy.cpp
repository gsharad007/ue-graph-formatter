/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FastAndSimplePositioningStrategy.h"
#include "FormatterGraph.h"

namespace
{
[[nodiscard]]
float FastAndSimpleNodeGap(const FFormatterGraphConfig& Config)
{
	const FFormatterLayoutSettings& Settings = Config.Settings;
	const bool bHorizontal = Config.LayoutDirection == EFormatterLayoutDirection::Horizontal;
	float Spacing = static_cast<float>(bHorizontal ? Settings.VerticalSpacing : Settings.HorizontalSpacing);
	if (Config.GraphKind == EFormatterGraphKind::ParameterGroup)
	{
		Spacing *= bHorizontal ? Settings.SpacingFactorOfGroup.Y : Settings.SpacingFactorOfGroup.X;
	}
	return Spacing;
}
} // namespace

TArray<FFormatterNode*> FFastAndSimplePositioningStrategy::GetSortedAdjacencies(
	FFormatterNode* Node, EFormatterAdjacentLayer Layer
) const
{
	TArray<FFormatterNode*> Result = Layer == EFormatterAdjacentLayer::Upper ? Node->GetUppers() : Node->GetLowers();
	Result.Sort(
		[this](const FFormatterNode& A, const FFormatterNode& B)
		{
			return PosMap.FindChecked(const_cast<FFormatterNode*>(&A))
				 < PosMap.FindChecked(const_cast<FFormatterNode*>(&B));
		}
	);
	return Result;
}

void FFastAndSimplePositioningStrategy::Initialize()
{
	for (auto& Layer : LayeredNodes)
	{
		for (int32 i = 0; i < Layer.Num(); i++)
		{
			PosMap.Add(Layer[i], i);
			if (i != 0) { PredecessorMap.Add(Layer[i], Layer[i - 1]); }
			else
			{
				PredecessorMap.Add(Layer[i], nullptr);
			}
			if (i != Layer.Num() - 1) { SuccessorMap.Add(Layer[i], Layer[i + 1]); }
			else
			{
				SuccessorMap.Add(Layer[i], nullptr);
			}
		}
	}
	MarkConflicts();
}

void FFastAndSimplePositioningStrategy::MarkConflicts()
{
	ConflictMarks.Empty();
	for (int32 i = 1; i < LayeredNodes.Num() - 1; i++)
	{
		int32 k0 = 0;
		int32 l = 0;
		for (int32 l1 = 0; l1 < LayeredNodes[i + 1].Num(); l1++)
		{
			auto Node = LayeredNodes[i + 1][l1];
			bool IsCrossingInnerSegment = Node->IsCrossingInnerSegment(LayeredNodes[i + 1], LayeredNodes[i]);
			if (l1 == LayeredNodes[i + 1].Num() - 1 || IsCrossingInnerSegment)
			{
				int32 k1 = LayeredNodes[i].Num();
				if (IsCrossingInnerSegment)
				{
					const TArray<FFormatterNode*> Uppers = GetSortedAdjacencies(Node, EFormatterAdjacentLayer::Upper);
					if (Uppers.Num() > 0) { k1 = PosMap.FindChecked(Uppers[Uppers.Num() / 2]); }
				}
				while (l <= l1)
				{
					FFormatterNode* LowerNode = LayeredNodes[i + 1][l];
					const TArray<FFormatterNode*> UpperNodes =
						GetSortedAdjacencies(LowerNode, EFormatterAdjacentLayer::Upper);
					for (auto UpperNode : UpperNodes)
					{
						const int32 k = PosMap.FindChecked(UpperNode);
						if (k < k0 || k > k1) { ConflictMarks.AddUnique(UpperNode, LowerNode); }
					}
					++l;
				}
				k0 = k1;
			}
		}
	}
}

void FFastAndSimplePositioningStrategy::DoVerticalAlignment()
{
	RootMap.Empty();
	AlignMap.Empty();
	for (auto Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			RootMap.Add(Node, Node);
			AlignMap.Add(Node, Node);
		}
	}
	int32 LayerStep = bUpperDirection ? 1 : -1;
	int32 LayerStart = bUpperDirection ? 0 : LayeredNodes.Num() - 1;
	int32 LayerEnd = bUpperDirection ? LayeredNodes.Num() : -1;
	for (int32 i = LayerStart; i != LayerEnd; i += LayerStep)
	{
		float Weight = 0.0f;
		int32 Guide = bLeftDirection ? -1 : INT_MAX;
		int32 Step = bLeftDirection ? 1 : -1;
		int32 Start = bLeftDirection ? 0 : LayeredNodes[i].Num() - 1;
		int32 End = bLeftDirection ? LayeredNodes[i].Num() : -1;
		for (int32 k = Start; k != End; k += Step)
		{
			auto Node = LayeredNodes[i][k];
			auto Adjacencies = GetSortedAdjacencies(
				Node, bUpperDirection ? EFormatterAdjacentLayer::Upper : EFormatterAdjacentLayer::Lower
			);
			if (Adjacencies.Num() > 0)
			{
				int32 ma = FMath::TruncToInt((Adjacencies.Num() + 1) / 2.0f - 1);
				int32 mb = FMath::CeilToInt((Adjacencies.Num() + 1) / 2.0f - 1);
				for (int32 m = ma; m <= mb; m++)
				{
					if (AlignMap[Node] == Node)
					{
						auto& MedianNode = Adjacencies[m];
						const bool IsMarked = bUpperDirection ? ConflictMarks.FindPair(MedianNode, Node) != nullptr
															  : ConflictMarks.FindPair(Node, MedianNode) != nullptr;
						float MaxWeight = MedianNode->GetMaxWeight(bUpperDirection ? EGPD_Output : EGPD_Input);
						float LinkWeight = Node->GetMaxWeightToNode(MedianNode, bUpperDirection ? EGPD_Input : EGPD_Output);
						const auto MedianNodePos = PosMap[MedianNode];
						bool IsGuideAccepted = bLeftDirection ? MedianNodePos > Guide : MedianNodePos < Guide;
						if (!IsMarked)
						{
							if (IsGuideAccepted && LinkWeight == MaxWeight)
							{
								AlignMap[MedianNode] = Node;
								RootMap[Node] = RootMap[MedianNode];
								AlignMap[Node] = RootMap[Node];
								Guide = MedianNodePos;
							}
						}
					}
				}
			}
		}
	}
}

void FFastAndSimplePositioningStrategy::DoHorizontalCompaction()
{
	SinkMap.Empty();
	ShiftMap.Empty();
	XMap->Empty();
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			SinkMap.Add(Node, Node);
			if (bLeftDirection) { ShiftMap.Add(Node, FLT_MAX); }
			else
			{
				ShiftMap.Add(Node, -FLT_MAX);
			}
			XMap->Add(Node, NAN);
		}
	}
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			if (RootMap[Node] == Node) { PlaceBlock(Node); }
		}
	}
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			auto& RootNode = RootMap[Node];
			(*XMap)[Node] = (*XMap)[RootNode];
		}
	}
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			auto& RootNode = RootMap[Node];
			const float Shift = ShiftMap[SinkMap[RootNode]];
			if ((bLeftDirection && Shift < FLT_MAX) || (!bLeftDirection && Shift > -FLT_MAX))
			{
				(*XMap)[Node] = (*XMap)[Node] + Shift;
			}
		}
	}
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			(*XMap)[Node] += InnerShiftMap[Node];
		}
	}
}

void FFastAndSimplePositioningStrategy::PlaceBlock(FFormatterNode* BlockRoot)
{
	if (FMath::IsNaN((*XMap)[BlockRoot]))
	{
		bool Initial = true;
		(*XMap)[BlockRoot] = 0;
		auto Node = BlockRoot;
		do
		{
			const auto Adjacency = bLeftDirection ? PredecessorMap[Node] : SuccessorMap[Node];
			if (Adjacency != nullptr)
			{
				const float AdjacencyHeight = bHorizontalDirection ? Adjacency->Size.Y : Adjacency->Size.X;
				const float NodeHeight = bHorizontalDirection ? Node->Size.Y : Node->Size.X;
				const float Spacing = NodeGap;

				const auto PrevBlockRoot = RootMap[Adjacency];
				PlaceBlock(PrevBlockRoot);
				if (SinkMap[BlockRoot] == BlockRoot) { SinkMap[BlockRoot] = SinkMap[PrevBlockRoot]; }
				if (SinkMap[BlockRoot] != SinkMap[PrevBlockRoot])
				{
					float LeftShift = (*XMap)[BlockRoot] - (*XMap)[PrevBlockRoot] + InnerShiftMap[Node]
									- InnerShiftMap[Adjacency] - AdjacencyHeight - Spacing;
					float RightShift = (*XMap)[BlockRoot] - (*XMap)[PrevBlockRoot] - InnerShiftMap[Node]
									 + InnerShiftMap[Adjacency] + NodeHeight + Spacing;
					float Shift = bLeftDirection ? FMath::Min(ShiftMap[SinkMap[PrevBlockRoot]], LeftShift)
												 : FMath::Max(ShiftMap[SinkMap[PrevBlockRoot]], RightShift);
					ShiftMap[SinkMap[PrevBlockRoot]] = Shift;
				}
				else
				{
					float LeftShift = InnerShiftMap[Adjacency] + AdjacencyHeight - InnerShiftMap[Node] + Spacing;
					float RightShift = -NodeHeight - Spacing + InnerShiftMap[Adjacency] - InnerShiftMap[Node];
					float Shift = bLeftDirection ? LeftShift : RightShift;
					float Position = (*XMap)[PrevBlockRoot] + Shift;
					if (Initial)
					{
						(*XMap)[BlockRoot] = Position;
						Initial = false;
					}
					else
					{
						Position = bLeftDirection ? FMath::Max((*XMap)[BlockRoot], Position)
												  : FMath::Min((*XMap)[BlockRoot], Position);
						(*XMap)[BlockRoot] = Position;
					}
				}
			}
			Node = AlignMap[Node];
		}
		while (Node != BlockRoot);
	}
}

void FFastAndSimplePositioningStrategy::CalculateInnerShift()
{
	const EFormatterLayoutDirection LayoutDirection = Config.LayoutDirection;
	InnerShiftMap.Empty();
	BlockWidthMap.Empty();
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			if (RootMap[Node] == Node)
			{
				InnerShiftMap.Add(Node, 0);
				float Left = 0, Right = bHorizontalDirection ? Node->Size.Y : Node->Size.X;
				auto RootNode = Node;
				auto UpperNode = Node;
				auto LowerNode = AlignMap[RootNode];
				while (true)
				{
					const float UpperPosition = UpperNode->GetLinkedPositionToNode(
						LowerNode, bUpperDirection ? EGPD_Output : EGPD_Input, LayoutDirection
					);
					const float LowerPosition = LowerNode->GetLinkedPositionToNode(
						UpperNode, bUpperDirection ? EGPD_Input : EGPD_Output, LayoutDirection
					);
					const float Shift = InnerShiftMap[UpperNode] + UpperPosition - LowerPosition;
					InnerShiftMap.FindOrAdd(LowerNode) = Shift;
					Left = FMath::Min(Left, Shift);
					Right = FMath::Max(Right, Shift + (bHorizontalDirection ? LowerNode->Size.Y : LowerNode->Size.X));
					UpperNode = LowerNode;
					LowerNode = AlignMap[UpperNode];
					if (LowerNode == RootNode) { break; }
				}
				auto CheckNode = Node;
				do
				{
					InnerShiftMap[CheckNode] -= Left;
					CheckNode = AlignMap[CheckNode];
				}
				while (CheckNode != Node);
				BlockWidthMap.FindOrAdd(Node) = Right - Left;
			}
		}
	}
}

void FFastAndSimplePositioningStrategy::Sweep()
{
	bUpperDirection = true;
	bLeftDirection = true;
	XMap = &UpperLeftPositionMap;
	DoOnePass();

	bUpperDirection = true;
	bLeftDirection = false;
	XMap = &UpperRightPositionMap;
	DoOnePass();

	bUpperDirection = false;
	bLeftDirection = true;
	XMap = &LowerLeftPositionMap;
	DoOnePass();

	bUpperDirection = false;
	bLeftDirection = false;
	XMap = &LowerRightPositionMap;
	DoOnePass();

	Combine();
}

void FFastAndSimplePositioningStrategy::Combine()
{
	TArray<TMap<FFormatterNode*, float>> Layouts = {
		UpperLeftPositionMap, UpperRightPositionMap, LowerLeftPositionMap, LowerRightPositionMap
	};
	TArray<TTuple<float, float>> Bounds;
	Bounds.SetNumUninitialized(Layouts.Num());
	int32 MinWidthIndex = -1;
	float MinWidth = FLT_MAX;
	for (int32 i = 0; i < Layouts.Num(); i++)
	{
		auto& Layout = Layouts[i];
		float LeftMost = FLT_MAX, RightMost = -FLT_MAX;
		for (auto& Pair : Layout)
		{
			if (Pair.Value < LeftMost) { LeftMost = Pair.Value; }
			if (Pair.Value > RightMost) { RightMost = Pair.Value; }
		}
		if (RightMost - LeftMost < MinWidth)
		{
			MinWidth = RightMost - LeftMost;
			MinWidthIndex = i;
		}
		Bounds[i] = TTuple<float, float>(LeftMost, RightMost);
	}
	for (int32 i = 0; i < Layouts.Num(); i++)
	{
		if (i != MinWidthIndex)
		{
			float Offset = Bounds[MinWidthIndex].Get<0>() - Bounds[i].Get<0>();
			for (auto& Pair : Layouts[i])
			{
				Pair.Value += Offset;
			}
		}
	}
	const bool bTopLayout = Config.Settings.PositioningAlgorithm
						 == EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodTop;
	for (auto& Layer : LayeredNodes)
	{
		for (auto Node : Layer)
		{
			const float Narrowest = Layouts[MinWidthIndex][Node];
			TArray Values = { Layouts[0][Node], Layouts[1][Node], Layouts[2][Node], Layouts[3][Node] };
			Values.Sort();
			CombinedPositionMap.Add(Node, bHorizontalDirection && bTopLayout ? Narrowest : (Values[1] + Values[2]) / 2.0f);
		}
	}
	XMap = &CombinedPositionMap;
}

void FFastAndSimplePositioningStrategy::DoOnePass()
{
	DoVerticalAlignment();
	CalculateInnerShift();
	DoHorizontalCompaction();
}

FFastAndSimplePositioningStrategy::FFastAndSimplePositioningStrategy(
	TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterGraphConfig& InConfig
)
	: IPositioningStrategy(InLayeredNodes)
	, Config(InConfig)
	, bHorizontalDirection(InConfig.LayoutDirection == EFormatterLayoutDirection::Horizontal)
	, NodeGap(FastAndSimpleNodeGap(InConfig))
{
	FFormatterNode* FirstNode = FindFirstNode(InLayeredNodes);
	if (FirstNode == nullptr) { return; }
	const FVector2D LayerGap = Config.Settings.LayerGap(Config.LayoutDirection, Config.GraphKind);
	const auto LayersBound = FFormatterGraph::CalculateLayersBound(InLayeredNodes, LayerGap);
	const FVector2D OldPosition = FirstNode->GetPosition();
	Initialize();
	Sweep();
	PlaceLayers(LayersBound);
	TotalBound = ShiftLayersAndBound(InLayeredNodes, OldPosition - FirstNode->GetPosition());
}

void FFastAndSimplePositioningStrategy::PlaceLayers(const TArray<FBox2D>& LayersBound)
{
	for (int i = 0; i < LayeredNodes.Num(); i++)
	{
		auto& Layer = LayeredNodes[i];
		for (auto Node : Layer)
		{
			float X, Y;
			float *pX, *pY;
			if (bHorizontalDirection)
			{
				pX = &X;
				pY = &Y;
			}
			else
			{
				pX = &Y;
				pY = &X;
			}
			if (Node->InEdges.Num() == 0)
			{
				if (bHorizontalDirection) { *pX = LayersBound[i].Max.X - Node->Size.X; }
				else
				{
					*pX = LayersBound[i].Max.Y - Node->Size.Y;
				}
			}
			else
			{
				if (bHorizontalDirection) { *pX = LayersBound[i].Min.X; }
				else
				{
					*pX = LayersBound[i].Min.Y;
				}
			}
			*pY = (*XMap)[Node];
			Node->SetPosition(FVector2D(X, Y));
		}
	}
}
