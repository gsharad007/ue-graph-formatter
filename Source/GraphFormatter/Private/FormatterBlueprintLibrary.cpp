/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterBlueprintLibrary.h"

#include "FormatterLog.h"
#include "UObject/Package.h"

namespace
{
[[nodiscard]]
FFormatterNode* FindLiveNode(const UFormatterNode* Node)
{
	const UFormatterGraph* Owner = Node != nullptr ? Cast<UFormatterGraph>(Node->GetOuter()) : nullptr;
	return Owner != nullptr && Owner->Graph != nullptr ? Node->Node : nullptr;
}

[[nodiscard]]
FFormatterPin* FindLivePin(const UFormatterPin* Pin)
{
	const UFormatterNode* Owner = Pin != nullptr ? Cast<UFormatterNode>(Pin->GetOuter()) : nullptr;
	return FindLiveNode(Owner) != nullptr ? Pin->Pin : nullptr;
}

TArray<TSet<FFormatterNode*>> FindIsolated(const TArray<FFormatterNode*>& Nodes)
{
	TArray<TSet<FFormatterNode*>> Result;
	TSet<FFormatterNode*> CheckedNodes;
	TArray<FFormatterNode*> Stack;
	for (auto Node : Nodes)
	{
		if (!CheckedNodes.Contains(Node))
		{
			CheckedNodes.Add(Node);
			Stack.Push(Node);
		}
		TSet<FFormatterNode*> IsolatedNodes;
		while (Stack.Num() != 0)
		{
			FFormatterNode* Top = Stack.Pop();
			IsolatedNodes.Add(Top);
			TArray<FFormatterNode*> ConnectedNodes = Top->GetSuccessors();
			TArray<FFormatterNode*> Predecessors = Top->GetPredecessors();
			ConnectedNodes.Append(Predecessors);
			for (auto ConnectedNode : ConnectedNodes)
			{
				if (!CheckedNodes.Contains(ConnectedNode))
				{
					Stack.Push(ConnectedNode);
					CheckedNodes.Add(ConnectedNode);
				}
			}
		}
		if (IsolatedNodes.Num() != 0) { Result.Add(IsolatedNodes); }
	}
	return Result;
}

void SortByReadingOrder(TArray<FFormatterNode*>& Nodes, const EFormatterLayoutDirection LayoutDirection)
{
	Nodes.Sort(
		[LayoutDirection](const FFormatterNode& A, const FFormatterNode& B)
		{
			return LayoutDirection == EFormatterLayoutDirection::Vertical ? A.GetPosition().X < B.GetPosition().X
																		  : A.GetPosition().Y < B.GetPosition().Y;
		}
	);
}

[[nodiscard]]
FFormatterGraph* BuildIsolatedGraph(const TArray<FFormatterNode*>& Nodes, const FFormatterGraphConfig& Config)
{
	const TArray<TSet<FFormatterNode*>> Components = FindIsolated(Nodes);
	if (Components.IsEmpty()) { return new FFormatterGraph(Config); }
	const auto MakeConnected = [&Config](const TSet<FFormatterNode*>& Component)
	{
		FConnectedGraph* Connected = new FConnectedGraph(Config);
		for (FFormatterNode* Node : Component)
		{
			Connected->AddNode(Node);
		}
		return Connected;
	};
	if (Components.Num() == 1) { return MakeConnected(Components[0]); }
	FDisconnectedGraph* Disconnected = new FDisconnectedGraph(Config);
	for (const TSet<FFormatterNode*>& Component : Components)
	{
		Disconnected->AddGraph(MakeConnected(Component));
	}
	return Disconnected;
}

[[nodiscard]]
FFormatterLayoutSettings WithLibrarySettings(FFormatterLayoutSettings Layout, const FGraphFormatterSettings& Settings)
{
	Layout.HorizontalSpacing = Settings.HorizontalSpacing;
	Layout.VerticalSpacing = Settings.VerticalSpacing;
	Layout.MaxOrderingIterations = Settings.MaxOrderingIterations;
	Layout.PositioningAlgorithm = Settings.PositioningAlgorithm;
	return Layout;
}
} // namespace

void UFormatterGraph::BeginDestroy()
{
	delete Graph;
	Graph = nullptr;
	Super::BeginDestroy();
}

UFormatterGraph* UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection InLayoutDirection)
{
	UFormatterGraph* FormatterGraph = NewObject<UFormatterGraph>(GetTransientPackage());
	FormatterGraph->Config.LayoutDirection = InLayoutDirection;
	FormatterGraph->Graph = new FFormatterGraph(FormatterGraph->Config);
	return FormatterGraph;
}

void UGraphLayoutLibrary::DestroyGraph(UFormatterGraph* Graph)
{
	if (!Graph) { return; }
	delete Graph->Graph;
	Graph->Graph = nullptr;
	Graph->NodeWrappers.Empty();
}

UFormatterNode* UGraphLayoutLibrary::AddNode(UFormatterGraph* Graph, FVector2D Position, FVector2D Size, UFormatterGraph* SubGraph)
{
	if (!Graph || !Graph->Graph) { return nullptr; }
	if (SubGraph && (SubGraph == Graph || !SubGraph->Graph))
	{
		UE_LOG(
			LogGraphFormatter, Warning, TEXT("AddNode: the sub-graph is the target graph, destroyed, or already attached to a node.")
		);
		return nullptr;
	}
	FFormatterNode* Node = new FFormatterNode();
	Node->Size = Size;
	Node->SetPosition(Position);
	if (SubGraph)
	{
		Node->SetSubGraph(SubGraph->Graph);
		SubGraph->Graph = nullptr;
		Graph->NodeWrappers.Append(SubGraph->NodeWrappers);
	}
	UFormatterNode* FormatterNode = NewObject<UFormatterNode>(Graph);
	FormatterNode->Node = Node;
	Node->OriginalNode = FormatterNode;
	Graph->Graph->AddNode(Node);
	Graph->NodeWrappers.Add(FormatterNode);
	return FormatterNode;
}

UFormatterPin* UGraphLayoutLibrary::AddPin(UFormatterNode* Node, FVector2D Offset, EFormatterPinDirection Direction)
{
	FFormatterNode* LiveNode = FindLiveNode(Node);
	if (LiveNode == nullptr) { return nullptr; }
	FFormatterPin* Pin = new FFormatterPin();
	Pin->Guid = FGuid::NewGuid();
	Pin->Direction = Direction;
	Pin->NodeOffset = Offset;
	Pin->OwningNode = LiveNode;
	UFormatterPin* FormatterPin = NewObject<UFormatterPin>(Node);
	FormatterPin->Pin = Pin;
	Pin->OriginalPin = FormatterPin;
	LiveNode->AddPin(Pin);
	Node->PinWrappers.Add(FormatterPin);
	return FormatterPin;
}

void UGraphLayoutLibrary::Connect(UFormatterPin* From, UFormatterPin* To)
{
	FFormatterPin* FromPin = FindLivePin(From);
	FFormatterPin* ToPin = FindLivePin(To);
	if (FromPin == nullptr || ToPin == nullptr) { return; }
	if (FromPin->Direction == EFormatterPinDirection::In || ToPin->Direction == EFormatterPinDirection::Out)
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Connect: the edge must run from an output pin to an input pin."));
		return;
	}
	const UFormatterNode* FromNode = Cast<UFormatterNode>(From->GetOuter());
	const UFormatterNode* ToNode = Cast<UFormatterNode>(To->GetOuter());
	if (FromNode->GetOuter() != ToNode->GetOuter())
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Connect: the pins belong to different graphs; cross-graph edges are not supported."));
		return;
	}
	FromNode->Node->Connect(FromPin, ToPin);
	ToNode->Node->Connect(ToPin, FromPin);
}

void UGraphLayoutLibrary::ApplySettings(UFormatterGraph* Graph, const FGraphFormatterSettings& Settings)
{
	if (!Graph || !Graph->Graph) { return; }
	Graph->Config.Settings = WithLibrarySettings(Graph->Config.Settings, Settings);
}

void UGraphLayoutLibrary::Format(UFormatterGraph* Graph)
{
	if (!Graph || !Graph->Graph) { return; }
	TArray<FFormatterNode*> Nodes = Graph->Graph->ReleaseNodes();
	delete Graph->Graph;
	SortByReadingOrder(Nodes, Graph->Config.LayoutDirection);
	Graph->Graph = BuildIsolatedGraph(Nodes, Graph->Config);
	Graph->Graph->Format();
}

FBox2D UGraphLayoutLibrary::GetTotalBound(UFormatterGraph* Graph)
{
	if (Graph && Graph->Graph) { return Graph->Graph->GetTotalBound(); }
	else
	{
		return FBox2d(ForceInit);
	}
}

void UGraphLayoutLibrary::ShiftBy(UFormatterGraph* Graph, FVector2D Offset)
{
	if (!Graph || !Graph->Graph) { return; }
	Graph->Graph->OffsetBy(Offset);
}

TMap<UFormatterNode*, FBox2D> UGraphLayoutLibrary::GetBoundMap(UFormatterGraph* Graph)
{
	TMap<UFormatterNode*, FBox2D> Result;
	if (!Graph || !Graph->Graph) { return Result; }
	const TMap<void*, FBox2D> BoundMap = Graph->Graph->GetBoundMap();
	for (const TObjectPtr<UFormatterNode>& Wrapper : Graph->NodeWrappers)
	{
		UFormatterNode* Node = Wrapper.Get();
		if (const FBox2D* Bound = IsValid(Node) ? BoundMap.Find(Node) : nullptr) { Result.Add(Node, *Bound); }
	}
	return Result;
}
