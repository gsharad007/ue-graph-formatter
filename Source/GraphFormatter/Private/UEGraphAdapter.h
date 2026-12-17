// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "FormatterGraph.h"

class UEdGraphNode_Comment;

enum class EFormatterConnectCenterSide : uint8
{
	LinkedPins,
	SelectedPins,
};

class UEGraphAdapter
{
public:
	[[nodiscard]]
	static TUniquePtr<FFormatterGraph> Build(const TSet<UEdGraphNode*>& Nodes, const FFormatterGraphConfig& Config);
	static TArray<UEdGraphNode_Comment*> GetSortedCommentNodes(const TSet<UEdGraphNode*>& SelectedNodes);
	[[nodiscard]]
	static TUniquePtr<FFormatterNode> CollapseCommentNode(
		UEdGraphNode* CommentNode, const TSet<UEdGraphNode*>& NodesUnderComment, const FFormatterGraphConfig& ParentConfig
	);
	[[nodiscard]]
	static TUniquePtr<FFormatterNode> CollapseGroup(
		UEdGraphNode* MainNode, const TSet<UEdGraphNode*>& Group, const FFormatterGraphConfig& ParentConfig
	);
	static TSet<UEdGraphNode*> GetDirectConnected(const TSet<UEdGraphNode*>& SelectedNodes, EFormatterPinDirection Option);
	static TSet<UEdGraphNode*> GetNodesConnected(const TSet<UEdGraphNode*>& SelectedNodes, EFormatterPinDirection Option);
	[[nodiscard]]
	static TOptional<FVector2D> GetNodesConnectCenter(
		const TSet<UEdGraphNode*>& SelectedNodes,
		EFormatterPinDirection Option,
		EFormatterConnectCenterSide Side = EFormatterConnectCenterSide::LinkedPins
	);
	static void BuildNodes(FFormatterGraph* Graph, TSet<UEdGraphNode*> SelectedNodes);
	static void BuildEdges(
		TConstArrayView<FFormatterNode*> Nodes, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
	);
	static void BuildNodesAndEdges(FFormatterGraph* Graph, const TSet<UEdGraphNode*>& SelectedNodes);
	[[nodiscard]]
	static TArray<FFormatterEdge> GetEdgeForNode(
		const FFormatterNode* Node, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
	);
	[[nodiscard]]
	static TArray<TArray<FFormatterNode*>> FindComponents(TConstArrayView<FFormatterNode*> Nodes);
	static TSet<UEdGraphNode*> FindParamGroupForExecNode(
		UEdGraphNode* Node, const TSet<UEdGraphNode*>& Included, const TSet<UEdGraphNode*>& Excluded
	);

	static bool IsExecPin(const UEdGraphPin* Pin);
	static bool HasExecPin(const UEdGraphNode* Node);

	[[nodiscard]]
	static TUniquePtr<FFormatterNode> FormatterNodeFromUEGraphNode(UEdGraphNode* InNode);
	[[nodiscard]]
	static TUniquePtr<FConnectedGraph> BuildConnectedGraph(const TSet<UEdGraphNode*>& SelectedNodes, const FFormatterGraphConfig& Config);
};
