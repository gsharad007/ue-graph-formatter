// Copyright Unknown Worlds, Inc. All rights reserved.

#include "UEGraphAdapter.h"

#include "Formatter.h"

#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "Misc/Crc.h"

namespace
{
FGuid MakeStablePinGuid(const UEdGraphNode& Node, const UEdGraphPin& Pin, const int32 PinOrdinal)
{
#if WITH_EDITORONLY_DATA
	const FGuid Declared = Pin.PersistentGuid.IsValid() ? Pin.PersistentGuid : Pin.PinId;
#else
	const FGuid Declared = Pin.PinId;
#endif
	const FString Seed = FString::Printf(
		TEXT("%s|%s|%s|%d|%d|%s"),
		*Node.GetPathName(),
		*Node.NodeGuid.ToString(),
		*Declared.ToString(),
		PinOrdinal,
		static_cast<int32>(Pin.Direction.GetValue()),
		*Pin.PinName.ToString()
	);
	FGuid Result(
		FCrc::StrCrc32(*(Seed + TEXT("|A"))),
		FCrc::StrCrc32(*(Seed + TEXT("|B"))),
		FCrc::StrCrc32(*(Seed + TEXT("|C"))),
		FCrc::StrCrc32(*(Seed + TEXT("|D")))
	);
	if (!Result.IsValid()) { Result.D = 1; }
	return Result;
}

bool IsGraphNodeBefore(const UEdGraphNode& A, const UEdGraphNode& B, EFormatterLayoutDirection LayoutDirection)
{
	const int32 APrimary = LayoutDirection == EFormatterLayoutDirection::Vertical ? A.NodePosX : A.NodePosY;
	const int32 BPrimary = LayoutDirection == EFormatterLayoutDirection::Vertical ? B.NodePosX : B.NodePosY;
	if (APrimary != BPrimary) { return APrimary < BPrimary; }

	const int32 ASecondary = LayoutDirection == EFormatterLayoutDirection::Vertical ? A.NodePosY : A.NodePosX;
	const int32 BSecondary = LayoutDirection == EFormatterLayoutDirection::Vertical ? B.NodePosY : B.NodePosX;
	if (ASecondary != BSecondary) { return ASecondary < BSecondary; }
	if (A.NodeGuid != B.NodeGuid) { return A.NodeGuid < B.NodeGuid; }
	return A.GetPathName().Compare(B.GetPathName(), ESearchCase::CaseSensitive) < 0;
}

bool IsFormatterNodeBefore(const FFormatterNode& A, const FFormatterNode& B, EFormatterLayoutDirection LayoutDirection)
{
	const FVector2D APosition = A.GetPosition();
	const FVector2D BPosition = B.GetPosition();
	const double APrimary = LayoutDirection == EFormatterLayoutDirection::Vertical ? APosition.X : APosition.Y;
	const double BPrimary = LayoutDirection == EFormatterLayoutDirection::Vertical ? BPosition.X : BPosition.Y;
	if (APrimary != BPrimary) { return APrimary < BPrimary; }

	const double ASecondary = LayoutDirection == EFormatterLayoutDirection::Vertical ? APosition.Y : APosition.X;
	const double BSecondary = LayoutDirection == EFormatterLayoutDirection::Vertical ? BPosition.Y : BPosition.X;
	if (ASecondary != BSecondary) { return ASecondary < BSecondary; }
	return A.Guid < B.Guid;
}

void MarkAdapterComponent(FFormatterNode& Start, const int32 Component, TMap<FFormatterNode*, int32>& ComponentOf)
{
	TArray<FFormatterNode*> Stack{ &Start };
	ComponentOf.Add(&Start, Component);
	while (!Stack.IsEmpty())
	{
		const FFormatterNode* Top = Stack.Pop(EAllowShrinking::No);
		TArray<FFormatterNode*> Linked = Top->GetSuccessors();
		Linked.Append(Top->GetPredecessors());
		for (FFormatterNode* Node : Linked)
		{
			if (ComponentOf.Contains(Node)) { continue; }
			ComponentOf.Add(Node, Component);
			Stack.Push(Node);
		}
	}
}

[[nodiscard]]
TUniquePtr<FConnectedGraph> MakeAdapterComponentGraph(
	const TArray<FFormatterNode*>& Component,
	const FFormatterGraphConfig& Config,
	TMap<FFormatterNode*, TUniquePtr<FFormatterNode>>& Released
)
{
	TUniquePtr<FConnectedGraph> Graph = MakeUnique<FConnectedGraph>(Config);
	for (FFormatterNode* Node : Component)
	{
		Graph->AddNode(Released.FindAndRemoveChecked(Node));
	}
	return Graph;
}
} // namespace

TUniquePtr<FFormatterGraph> UEGraphAdapter::Build(const TSet<UEdGraphNode*>& Nodes, const FFormatterGraphConfig& Config)
{
	TUniquePtr<FConnectedGraph> Whole = BuildConnectedGraph(Nodes, Config);
	const TArray<TArray<FFormatterNode*>> Components = FindComponents(Whole->GetNodes());
	if (Components.Num() <= 1) { return Whole; }

	TMap<FFormatterNode*, TUniquePtr<FFormatterNode>> Released;
	for (TUniquePtr<FFormatterNode>& Node : Whole->ReleaseNodes())
	{
		FFormatterNode* Key = Node.Get();
		Released.Add(Key, MoveTemp(Node));
	}
	TUniquePtr<FDisconnectedGraph> DisconnectedGraph = MakeUnique<FDisconnectedGraph>(Config);
	for (const TArray<FFormatterNode*>& Component : Components)
	{
		DisconnectedGraph->AddGraph(MakeAdapterComponentGraph(Component, Config, Released));
	}
	return DisconnectedGraph;
}

TArray<TArray<FFormatterNode*>> UEGraphAdapter::FindComponents(TConstArrayView<FFormatterNode*> Nodes)
{
	TMap<FFormatterNode*, int32> ComponentOf;
	int32 ComponentCount = 0;
	for (FFormatterNode* Node : Nodes)
	{
		if (!ComponentOf.Contains(Node)) { MarkAdapterComponent(*Node, ComponentCount++, ComponentOf); }
	}
	TArray<TArray<FFormatterNode*>> Result;
	Result.SetNum(ComponentCount);
	for (FFormatterNode* Node : Nodes)
	{
		Result[ComponentOf.FindChecked(Node)].Add(Node);
	}
	return Result;
}

TArray<UEdGraphNode_Comment*> UEGraphAdapter::GetSortedCommentNodes(const TSet<UEdGraphNode*>& SelectedNodes)
{
	TArray<UEdGraphNode_Comment*> CommentNodes;
	for (auto Node : SelectedNodes)
	{
		if (Node->IsA(UEdGraphNode_Comment::StaticClass()))
		{
			auto CommentNode = Cast<UEdGraphNode_Comment>(Node);
			CommentNodes.Add(CommentNode);
		}
	}
	CommentNodes.Sort(
		[](const UEdGraphNode_Comment& A, const UEdGraphNode_Comment& B)
		{
			if (A.CommentDepth != B.CommentDepth) { return A.CommentDepth < B.CommentDepth; }
			return IsGraphNodeBefore(A, B, EFormatterLayoutDirection::Horizontal);
		}
	);
	return CommentNodes;
}

TUniquePtr<FFormatterNode> UEGraphAdapter::CollapseCommentNode(
	UEdGraphNode* CommentNode, const TSet<UEdGraphNode*>& NodesUnderComment, const FFormatterGraphConfig& ParentConfig
)
{
	TUniquePtr<FFormatterNode> Node = FormatterNodeFromUEGraphNode(CommentNode);
	if (NodesUnderComment.Num() > 0)
	{
		TUniquePtr<FFormatterGraph> SubGraph = Build(NodesUnderComment, ParentConfig.WithKind(EFormatterGraphKind::Ordinary));
		const float BorderHeight = FFormatter::Instance().GetCommentNodeTitleHeight(CommentNode);
		const int32 Border = ParentConfig.Settings.CommentBorder;
		SubGraph->SetBorder(Border, BorderHeight + Border, Border, Border);
		Node->SetSubGraph(MoveTemp(SubGraph));
	}
	return Node;
}

TUniquePtr<FFormatterNode> UEGraphAdapter::CollapseGroup(
	UEdGraphNode* MainNode, const TSet<UEdGraphNode*>& Group, const FFormatterGraphConfig& ParentConfig
)
{
	TUniquePtr<FFormatterNode> Node = MakeUnique<FFormatterNode>();
	Node->Guid = MainNode->NodeGuid;
	Node->SetPosition(FVector2D(MainNode->NodePosX, MainNode->NodePosY));
	Node->OriginalNode = MainNode;
	TUniquePtr<FConnectedGraph> SubGraph = BuildConnectedGraph(Group, ParentConfig.WithKind(EFormatterGraphKind::ParameterGroup));
	SubGraph->SetBorder(0, 0, 0, 0);
	Node->SetSubGraph(MoveTemp(SubGraph));
	return Node;
}

namespace
{
[[nodiscard]]
bool PinFollowsDirection(const UEdGraphPin& Pin, const EFormatterPinDirection Option)
{
	return Option == EFormatterPinDirection::InOut
		|| (Option == EFormatterPinDirection::In && Pin.Direction == EGPD_Input)
		|| (Option == EFormatterPinDirection::Out && Pin.Direction == EGPD_Output);
}

[[nodiscard]]
TArray<UEdGraphNode*> LinkedNodesAlong(const UEdGraphNode& Node, const EFormatterPinDirection Option)
{
	TArray<UEdGraphNode*> Linked;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !PinFollowsDirection(*Pin, Option)) { continue; }
		for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			if (LinkedPin != nullptr) { Linked.Add(LinkedPin->GetOwningNodeUnchecked()); }
		}
	}
	return Linked;
}
} // namespace

TSet<UEdGraphNode*> UEGraphAdapter::GetDirectConnected(const TSet<UEdGraphNode*>& SelectedNodes, EFormatterPinDirection Option)
{
	TSet<UEdGraphNode*> DirectConnectedNodes;
	for (const UEdGraphNode* Node : SelectedNodes)
	{
		for (UEdGraphNode* LinkedNode : LinkedNodesAlong(*Node, Option))
		{
			if (!SelectedNodes.Contains(LinkedNode)) { DirectConnectedNodes.Add(LinkedNode); }
		}
	}
	return DirectConnectedNodes;
}

TSet<UEdGraphNode*> UEGraphAdapter::GetNodesConnected(const TSet<UEdGraphNode*>& SelectedNodes, EFormatterPinDirection Option)
{
	TSet<UEdGraphNode*> Result = GetDirectConnected(SelectedNodes, Option);
	TArray<UEdGraphNode*> Pending = Result.Array();
	while (!Pending.IsEmpty())
	{
		const UEdGraphNode* Node = Pending.Pop(EAllowShrinking::No);
		for (UEdGraphNode* LinkedNode : LinkedNodesAlong(*Node, Option))
		{
			if (SelectedNodes.Contains(LinkedNode) || Result.Contains(LinkedNode)) { continue; }
			Result.Add(LinkedNode);
			Pending.Add(LinkedNode);
		}
	}
	return Result;
}

TOptional<FVector2D> UEGraphAdapter::GetNodesConnectCenter(
	const TSet<UEdGraphNode*>& SelectedNodes, EFormatterPinDirection Option, EFormatterConnectCenterSide Side
)
{
	FBox2D Bound(ForceInit);
	for (auto Node : SelectedNodes)
	{
		for (auto Pin : Node->Pins)
		{
			if (FFormatter::Instance().IsBlueprint && !IsExecPin(Pin)) { continue; }
			if ((Option == EFormatterPinDirection::In && Pin->Direction == EGPD_Input)
				|| (Option == EFormatterPinDirection::Out && Pin->Direction == EGPD_Output)
				|| (Option == EFormatterPinDirection::InOut))
			{
				for (auto LinkedPin : Pin->LinkedTo)
				{
					auto LinkedNode = LinkedPin->GetOwningNodeUnchecked();
					if (!SelectedNodes.Contains(LinkedNode))
					{
						auto Pos = FFormatter::Instance().GetNodePosition(
							Side == EFormatterConnectCenterSide::SelectedPins ? Node : LinkedNode
						);
						auto PinOffset = FFormatter::Instance().GetPinOffset(
							Side == EFormatterConnectCenterSide::SelectedPins ? Pin : LinkedPin
						);
						auto LinkedPos = Pos + PinOffset;
						FBox2D PosZeroBound = FBox2D(LinkedPos, LinkedPos);
						Bound = Bound.bIsValid ? Bound + PosZeroBound : PosZeroBound;
					}
				}
			}
		}
	}
	if (!Bound.bIsValid) { return {}; }
	return Bound.GetCenter();
}

TSet<UEdGraphNode*> UEGraphAdapter::FindParamGroupForExecNode(
	UEdGraphNode* Node, const TSet<UEdGraphNode*>& Included, const TSet<UEdGraphNode*>& Excluded
)
{
	TSet<UEdGraphNode*> VisitedNodes;
	TArray<UEdGraphNode*> Stack;
	Stack.Push(Node);
	while (!Stack.IsEmpty())
	{
		auto StackNode = Stack.Pop();
		VisitedNodes.Add(StackNode);
		for (auto Pin : StackNode->Pins)
		{
			if (Pin->Direction != EGPD_Input || IsExecPin(Pin)) { continue; }
			for (auto LinkedPin : Pin->LinkedTo)
			{
				auto LinkedNode = LinkedPin->GetOwningNodeUnchecked();
				if (!Included.Contains(LinkedNode) || VisitedNodes.Contains(LinkedNode) || Excluded.Contains(LinkedNode)
					|| HasExecPin(LinkedNode))
				{
					continue;
				}
				Stack.Add(LinkedNode);
			}
		}
	}
	return VisitedNodes;
}

namespace
{
void CollapseSelectedComments(FFormatterGraph& Graph, TSet<UEdGraphNode*>& SelectedNodes)
{
	while (true)
	{
		const TArray<UEdGraphNode_Comment*> SortedCommentNodes = UEGraphAdapter::GetSortedCommentNodes(SelectedNodes);
		if (SortedCommentNodes.IsEmpty()) { return; }
		const int32 Depth = SortedCommentNodes[0]->CommentDepth;
		for (UEdGraphNode_Comment* CommentNode : SortedCommentNodes)
		{
			if (CommentNode->CommentDepth != Depth) { break; }
			const TSet<UEdGraphNode*> NodesUnderComment =
				SelectedNodes.Intersect(FFormatter::Instance().GetNodesUnderComment(CommentNode));
			SelectedNodes = SelectedNodes.Difference(NodesUnderComment);
			Graph.AddNode(UEGraphAdapter::CollapseCommentNode(CommentNode, NodesUnderComment, Graph.GetConfig()));
			SelectedNodes.Remove(CommentNode);
		}
	}
}

void CollapseParameterGroups(FFormatterGraph& Graph, TSet<UEdGraphNode*>& SelectedNodes)
{
	TArray<UEdGraphNode*> ExecNodes;
	for (UEdGraphNode* Node : SelectedNodes)
	{
		if (UEGraphAdapter::HasExecPin(Node)) { ExecNodes.Add(Node); }
	}
	const EFormatterLayoutDirection Direction = Graph.GetLayoutDirection();
	ExecNodes.Sort([Direction](const UEdGraphNode& A, const UEdGraphNode& B)
				   { return IsGraphNodeBefore(A, B, Direction); });
	const TSet<UEdGraphNode*> ParameterCandidates = SelectedNodes;
	TSet<UEdGraphNode*> ClaimedParameterNodes;
	for (UEdGraphNode* Node : ExecNodes)
	{
		TSet<UEdGraphNode*> Group =
			UEGraphAdapter::FindParamGroupForExecNode(Node, ParameterCandidates, ClaimedParameterNodes);
		if (Group.Num() < 2) { continue; }
		Graph.AddNode(UEGraphAdapter::CollapseGroup(Node, Group, Graph.GetConfig()));
		Group.Remove(Node);
		ClaimedParameterNodes.Append(Group);
		SelectedNodes = SelectedNodes.Difference(Group);
		SelectedNodes.Remove(Node);
	}
}
} // namespace

void UEGraphAdapter::BuildNodes(FFormatterGraph* Graph, TSet<UEdGraphNode*> SelectedNodes)
{
	CollapseSelectedComments(*Graph, SelectedNodes);
	if (FFormatter::Instance().IsBlueprint && Graph->GetGraphKind() == EFormatterGraphKind::Ordinary
		&& Graph->GetSettings().bEnableBlueprintParameterGroup)
	{
		CollapseParameterGroups(*Graph, SelectedNodes);
	}

	TArray<UEdGraphNode*> RemainingNodes = SelectedNodes.Array();
	RemainingNodes.Sort([Graph](const UEdGraphNode& A, const UEdGraphNode& B)
						{ return IsGraphNodeBefore(A, B, Graph->GetLayoutDirection()); });
	for (auto Node : RemainingNodes)
	{
		Graph->AddNode(FormatterNodeFromUEGraphNode(Node));
	}
}

void UEGraphAdapter::BuildEdges(
	TConstArrayView<FFormatterNode*> Nodes, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
)
{
	for (FFormatterNode* Node : Nodes)
	{
		const TArray<FFormatterEdge> Edges = GetEdgeForNode(Node, PinsMap, SelectedNodes);
		for (const FFormatterEdge& Edge : Edges)
		{
			Node->Connect(Edge.From, Edge.To, Edge.Weight);
		}
	}
}

void UEGraphAdapter::BuildNodesAndEdges(FFormatterGraph* Graph, const TSet<UEdGraphNode*>& SelectedNodes)
{
	BuildNodes(Graph, SelectedNodes);
	Graph->SortNodes([Graph](const FFormatterNode& A, const FFormatterNode& B)
			   { return IsFormatterNodeBefore(A, B, Graph->GetLayoutDirection()); });
	BuildEdges(Graph->GetNodes(), Graph->GetOriginalPinsMap(), SelectedNodes);
}

static float GetEdgeWeight(UEdGraphPin* StartPin)
{
	float weight = 1;
	if (StartPin->PinType.PinCategory == "exec") { weight = 99; }
	return weight;
}

TArray<FFormatterEdge> UEGraphAdapter::GetEdgeForNode(
	const FFormatterNode* Node, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
)
{
	TArray<FFormatterEdge> Result;
	if (Node->GetSubGraph())
	{
		const TSet<void*> InnerSelectedNodes = Node->GetSubGraph()->GetOriginalNodes();
		TArray<UEdGraphNode*> SortedInnerNodes;
		SortedInnerNodes.Reserve(InnerSelectedNodes.Num());
		for (void* InnerNode : InnerSelectedNodes)
		{
			SortedInnerNodes.Add(static_cast<UEdGraphNode*>(InnerNode));
		}
		SortedInnerNodes.Sort([Node](const UEdGraphNode& A, const UEdGraphNode& B)
							  { return IsGraphNodeBefore(A, B, Node->GetSubGraph()->GetLayoutDirection()); });
		for (UEdGraphNode* SelectedNode : SortedInnerNodes)
		{
			for (auto Pin : SelectedNode->Pins)
			{
				for (auto LinkedToPin : Pin->LinkedTo)
				{
					const auto LinkedToNode = LinkedToPin->GetOwningNodeUnchecked();
					if (InnerSelectedNodes.Contains(LinkedToNode) || !SelectedNodes.Contains(LinkedToNode))
					{
						continue;
					}
					FFormatterPin* From = PinsMap.FindChecked(Pin);
					FFormatterPin* To = PinsMap.FindChecked(LinkedToPin);
					Result.Add(FFormatterEdge{ From, To, GetEdgeWeight(Pin) });
				}
			}
		}
	}
	else
	{
		UEdGraphNode* OriginalNode = static_cast<UEdGraphNode*>(Node->OriginalNode);
		for (auto Pin : OriginalNode->Pins)
		{
			for (auto LinkedToPin : Pin->LinkedTo)
			{
				const auto LinkedToNode = LinkedToPin->GetOwningNodeUnchecked();
				if (!SelectedNodes.Contains(LinkedToNode)) { continue; }
				FFormatterPin* From = PinsMap.FindChecked(Pin);
				FFormatterPin* To = PinsMap.FindChecked(LinkedToPin);
				Result.Add(FFormatterEdge{ From, To, GetEdgeWeight(Pin) });
			}
		}
	}
	return Result;
}

bool UEGraphAdapter::IsExecPin(const UEdGraphPin* Pin) { return Pin->PinType.PinCategory == "Exec"; }

bool UEGraphAdapter::HasExecPin(const UEdGraphNode* Node)
{
	for (auto Pin : Node->Pins)
	{
		if (IsExecPin(Pin)) { return true; }
	}
	return false;
}

TUniquePtr<FFormatterNode> UEGraphAdapter::FormatterNodeFromUEGraphNode(UEdGraphNode* InNode)
{
	TUniquePtr<FFormatterNode> Node = MakeUnique<FFormatterNode>();
	Node->Guid = InNode->NodeGuid;
	Node->OriginalNode = InNode;
	Node->Size = FFormatter::Instance().GetNodeSize(InNode);
	Node->PathDepth = 0;
	Node->SetPosition(FVector2D(InNode->NodePosX, InNode->NodePosY));
	for (int32 PinOrdinal = 0; PinOrdinal < InNode->Pins.Num(); ++PinOrdinal)
	{
		UEdGraphPin* Pin = InNode->Pins[PinOrdinal];
		if (!Pin) { continue; }
		auto NewPin = MakeUnique<FFormatterPin>();
		NewPin->Guid = MakeStablePinGuid(*InNode, *Pin, PinOrdinal);
		NewPin->OriginalPin = Pin;
		NewPin->Direction = Pin->Direction == EGPD_Input ? EFormatterPinDirection::In : EFormatterPinDirection::Out;
		NewPin->OwningNode = Node.Get();
		NewPin->NodeOffset = FFormatter::Instance().GetPinOffset(Pin);
		Node->AddPin(MoveTemp(NewPin));
	}
	return Node;
}

TUniquePtr<FConnectedGraph> UEGraphAdapter::BuildConnectedGraph(const TSet<UEdGraphNode*>& SelectedNodes, const FFormatterGraphConfig& Config)
{
	TUniquePtr<FConnectedGraph> Graph = MakeUnique<FConnectedGraph>(Config);
	BuildNodesAndEdges(Graph.Get(), SelectedNodes);
	return Graph;
}
