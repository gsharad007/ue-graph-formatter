/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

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
	static FFormatterGraph* Build(const TSet<UEdGraphNode*>& Nodes, const FFormatterGraphConfig& Config);
	static TArray<UEdGraphNode_Comment*> GetSortedCommentNodes(const TSet<UEdGraphNode*>& SelectedNodes);
	[[nodiscard]]
	static FFormatterNode* CollapseCommentNode(
		UEdGraphNode* CommentNode, const TSet<UEdGraphNode*>& NodesUnderComment, const FFormatterGraphConfig& ParentConfig
	);
	[[nodiscard]]
	static FFormatterNode* CollapseGroup(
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
		const TArray<FFormatterNode*>& Nodes, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
	);
	static void BuildNodesAndEdges(
		FFormatterGraph* Graph,
		TArray<FFormatterNode*>& Nodes,
		const TMap<void*, FFormatterPin*>& PinsMap,
		const TSet<UEdGraphNode*>& SelectedNodes
	);
	[[nodiscard]]
	static TArray<FFormatterEdge> GetEdgeForNode(
		const FFormatterNode* Node, const TMap<void*, FFormatterPin*>& PinsMap, const TSet<UEdGraphNode*>& SelectedNodes
	);
	[[nodiscard]]
	static TArray<TArray<FFormatterNode*>> FindComponents(const TArray<FFormatterNode*>& Nodes);
	static TSet<UEdGraphNode*> FindParamGroupForExecNode(
		UEdGraphNode* Node, const TSet<UEdGraphNode*>& Included, const TSet<UEdGraphNode*>& Excluded
	);

	static bool IsExecPin(const UEdGraphPin* Pin);
	static bool HasExecPin(const UEdGraphNode* Node);

	static FFormatterNode* FormatterNodeFromUEGraphNode(UEdGraphNode* InNode);
	[[nodiscard]]
	static FConnectedGraph* BuildConnectedGraph(const TSet<UEdGraphNode*>& SelectedNodes, const FFormatterGraphConfig& Config);
};
