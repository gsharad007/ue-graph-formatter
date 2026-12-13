/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatChoice.h"
#include "Layout/SlateRect.h"

class FBlueprintEditor;
class FMaterialEditor;
class FSoundCueEditor;
class FBehaviorTreeEditor;
class SGraphEditor;
class SGraphNode;
class SGraphPanel;
class UEdGraph;
class UEdGraphNode;
class UEdGraphNode_Comment;
class UEdGraphPin;
struct FEdGraphEditAction;
struct FFormatterLayoutSettings;
enum class EFormatterLayoutDirection : uint8;

namespace GraphFormatter
{
struct FPlaceBlockSides
{
	FVector2D UpstreamCenter = FVector2D::ZeroVector;
	FSlateRect UpstreamBound;
	FVector2D DownstreamCenter = FVector2D::ZeroVector;
	FSlateRect DownstreamBound;
};

[[nodiscard]]
FVector2D ComputePlaceBlockOffset(
	const FPlaceBlockSides& Sides, EFormatterLayoutDirection Direction, const FFormatterLayoutSettings& Settings
);
} // namespace GraphFormatter

enum class EFormatGate : uint8
{
	Proceed,
	Stop,
};

enum class ENodesMoved : uint8
{
	None,
	Moved,
};

enum class EPendingFormatState : uint8
{
	Current,
	Stale,
};

enum class EPendingSelection : uint8
{
	Unchanged,
	Changed,
};

struct FFormatter
{
	static FFormatter& Instance();
	static bool IsAssetSupported(const UObject* Object);
	inline static bool IsAutoSizeComment = false;

	bool IsVerticalLayout = false;
	bool IsBehaviorTree = false;
	bool IsBlueprint = false;

	void SetCurrentEditor(SGraphEditor* Editor, UObject* Object);
	static SGraphEditor* FindGraphEditorForTopLevelWindow();
	static SGraphEditor* FindGraphEditorByCursor();

	SGraphPanel* GetCurrentPanel() const;
	SGraphNode* GetWidget(const UEdGraphNode* Node) const;
	TSet<UEdGraphNode*> GetAllNodes() const;
	float GetCommentNodeTitleHeight(const UEdGraphNode* Node) const;
	FVector2D GetNodeSize(const UEdGraphNode* Node) const;
	FVector2D GetNodePosition(const UEdGraphNode* Node) const;
	FVector2D GetPinOffset(const UEdGraphPin* Pin) const;
	FSlateRect GetNodesBound(const TSet<UEdGraphNode*>& Nodes) const;
	TSet<UEdGraphNode*> GetNodesUnderComment(const UEdGraphNode_Comment* CommentNode) const;

	[[nodiscard]]
	TOptional<GraphFormatter::FGraphFormattingStyle> PreCommand();
	void PostCommand();
	[[nodiscard]]
	ENodesMoved Translate(const TSet<UEdGraphNode*>& Nodes, FVector2D Offset) const;
	void Format(GraphFormatter::FFormatChoice Choice);
	void PlaceBlock();
	void CancelPendingFormat();

private:
	struct FPendingK2Format;
	struct FReadyK2Format;

	FFormatter();
	~FFormatter();
	FFormatter(FFormatter const&) = delete;
	void operator=(FFormatter const&) = delete;

	void FormatCurrentGraph(const GraphFormatter::FGraphFormattingStyle& Style, GraphFormatter::FFormatChoice Choice);
	void FormatGenericGraph(
		const TSet<UEdGraphNode*>& Nodes, const GraphFormatter::FGraphFormattingStyle& Style, GraphFormatter::FFormatChoice Choice
	);
	[[nodiscard]]
	EFormatGate FormatWithGenericLayout(const TSet<UEdGraphNode*>& Nodes, const FFormatterLayoutSettings& Settings);
	[[nodiscard]]
	TArray<TPair<UEdGraphNode*, FBox2D>> ComputeGenericLayout(
		const TSet<UEdGraphNode*>& Nodes, const FFormatterLayoutSettings& Settings
	) const;
	void PlaceSelectedBlock(const GraphFormatter::FGraphFormattingStyle& Style);

	void BeginK2Format(
		const TSet<UEdGraphNode*>& Nodes, GraphFormatter::K2::EK2WireRouting WireRouting, GraphFormatter::EFormatLayout Layout
	);
	void HandleK2PostTick(float DeltaTime);
	void HandlePendingGraphChanged(const FEdGraphEditAction& Action);
	[[nodiscard]]
	TOptional<FReadyK2Format> TakeReadyK2Format();
	[[nodiscard]]
	EPendingFormatState GetPendingFormatState(const SGraphEditor* Editor, const UEdGraph* Graph) const;
	[[nodiscard]]
	EPendingSelection GetPendingSelection(const SGraphEditor& Editor) const;
	[[nodiscard]]
	SGraphPanel* TakeEditablePanel(const SGraphEditor& Editor);
	[[nodiscard]]
	TSet<UEdGraphNode*> LivePendingScope(const UEdGraph& Graph) const;

	SGraphEditor* CurrentEditor = nullptr;
	SGraphPanel* CurrentPanel = nullptr;
	UEdGraph* CurrentGraph = nullptr;
	TUniquePtr<FPendingK2Format> PendingK2Format;
	FDelegateHandle K2PostTickHandle;
	FDelegateHandle K2GraphChangedHandle;
};
