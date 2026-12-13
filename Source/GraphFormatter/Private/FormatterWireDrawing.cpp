/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterWireDrawing.h"

#include "BlueprintConnectionDrawingPolicy.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "UObject/Package.h"

namespace GraphFormatter
{
namespace WireDrawingPrivate
{
class FStraightWireDrawingPolicy final : public FKismetConnectionDrawingPolicy
{
public:
	using FKismetConnectionDrawingPolicy::ComputeSplineTangent;
	using FKismetConnectionDrawingPolicy::FKismetConnectionDrawingPolicy;

	virtual FVector2f ComputeSplineTangent(const FVector2f&, const FVector2f&) const override
	{ return FVector2f::ZeroVector; }
};

[[nodiscard]]
EGraphWireDrawing InvertedDrawing(const EGraphWireDrawing Drawing)
{ return Drawing == EGraphWireDrawing::Straight ? EGraphWireDrawing::Editor : EGraphWireDrawing::Straight; }

[[nodiscard]]
EGraphWireDrawing DrawingOfStyle(const FGraphFormattingStyle& Style)
{ return Style.bIsValid ? Style.WireDrawing : EGraphWireDrawing::Editor; }
} // namespace WireDrawingPrivate

EWireDrawingScope WireDrawingScopeOf(const UClass* SchemaClass)
{
	// WHY: subclasses such as UAnimationGraphSchema have their own drawing policy factory (NodeFactory.cpp asks
	// each registered factory in turn), so only the exact K2 schema is served here.
	const bool bPlainBlueprint = SchemaClass != nullptr && SchemaClass == UEdGraphSchema_K2::StaticClass();
	return bPlainBlueprint ? EWireDrawingScope::Served : EWireDrawingScope::NotServed;
}

EGraphWireDrawing ResolveWireDrawing(
	const EWireDrawingScope Scope, const EGraphWireDrawing StyleDrawing, const EWireDrawingSession Session
)
{
	if (Scope == EWireDrawingScope::NotServed) { return EGraphWireDrawing::Editor; }
	return Session == EWireDrawingSession::Inverted ? WireDrawingPrivate::InvertedDrawing(StyleDrawing) : StyleDrawing;
}

FConnectionDrawingPolicy* FFormatterWireDrawing::CreateConnectionPolicy(
	const UEdGraphSchema* Schema,
	const int32 InBackLayerID,
	const int32 InFrontLayerID,
	const float ZoomFactor,
	const FSlateRect& InClippingRect,
	FSlateWindowElementList& InDrawElements,
	UEdGraph* InGraphObj
) const
{
	if (Schema == nullptr || InGraphObj == nullptr) { return nullptr; }
	if (DrawingFor(*InGraphObj) != EGraphWireDrawing::Straight) { return nullptr; }
	return new WireDrawingPrivate::FStraightWireDrawingPolicy(
		InBackLayerID, InFrontLayerID, ZoomFactor, InClippingRect, InDrawElements, InGraphObj
	);
}

void FFormatterWireDrawing::ToggleSession()
{
	Session = Session == EWireDrawingSession::Inverted ? EWireDrawingSession::FollowStyle : EWireDrawingSession::Inverted;
}

void FFormatterWireDrawing::ForgetStyles() { StyleDrawingByPackage.Reset(); }

EGraphWireDrawing FFormatterWireDrawing::DrawingFor(const UEdGraph& Graph) const
{
	const EWireDrawingScope Scope = WireDrawingScopeOf(Graph.Schema.Get());
	if (Scope == EWireDrawingScope::NotServed) { return EGraphWireDrawing::Editor; }
	return ResolveWireDrawing(Scope, StyleDrawingFor(Graph), Session);
}

EGraphWireDrawing FFormatterWireDrawing::StyleDrawingFor(const UEdGraph& Graph) const
{
	const UPackage* Package = Graph.GetOutermost();
	const FName PackageName = Package != nullptr ? Package->GetFName() : NAME_None;
	if (const EGraphWireDrawing* Cached = StyleDrawingByPackage.Find(PackageName)) { return *Cached; }
	const EGraphWireDrawing Drawing = WireDrawingPrivate::DrawingOfStyle(FGraphFormattingStyle::LoadForGraph(Graph));
	StyleDrawingByPackage.Add(PackageName, Drawing);
	return Drawing;
}
} // namespace GraphFormatter
