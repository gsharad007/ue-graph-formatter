/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "EdGraphUtilities.h"
#include "GraphFormattingStyle.h"

class FConnectionDrawingPolicy;
class FSlateRect;
class FSlateWindowElementList;
class UEdGraph;
class UEdGraphSchema;

namespace GraphFormatter
{
enum class EWireDrawingScope : uint8
{
	Served,
	NotServed,
};

enum class EWireDrawingSession : uint8
{
	FollowStyle,
	Inverted,
};

[[nodiscard]]
EWireDrawingScope WireDrawingScopeOf(const UClass* SchemaClass);

[[nodiscard]]
EGraphWireDrawing ResolveWireDrawing(EWireDrawingScope Scope, EGraphWireDrawing StyleDrawing, EWireDrawingSession Session);

class FFormatterWireDrawing final : public FGraphPanelPinConnectionFactory
{
public:
	virtual FConnectionDrawingPolicy* CreateConnectionPolicy(
		const UEdGraphSchema* Schema,
		int32 InBackLayerID,
		int32 InFrontLayerID,
		float ZoomFactor,
		const FSlateRect& InClippingRect,
		FSlateWindowElementList& InDrawElements,
		UEdGraph* InGraphObj
	) const override;

	void ToggleSession();
	void ForgetStyles();

	[[nodiscard]]
	EGraphWireDrawing DrawingFor(const UEdGraph& Graph) const;

private:
	[[nodiscard]]
	EGraphWireDrawing StyleDrawingFor(const UEdGraph& Graph) const;

	EWireDrawingSession Session{ EWireDrawingSession::FollowStyle };
	mutable TMap<FName, EGraphWireDrawing> StyleDrawingByPackage;
};
} // namespace GraphFormatter
