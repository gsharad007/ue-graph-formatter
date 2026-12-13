/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphCommandTarget.h"

#include "EdGraph/EdGraph.h"
#include "Formatter.h"

namespace GraphFormatter
{
namespace CommandTargetPrivate
{
[[nodiscard]]
UObject* FindToolbarObjectInChain(const UEdGraph& Graph, const TConstArrayView<TWeakObjectPtr<UObject>> ToolbarObjects)
{
	for (const TWeakObjectPtr<UObject>& WeakObject : ToolbarObjects)
	{
		UObject* Object = WeakObject.Get();
		if (Object != nullptr && Graph.IsIn(Object)) { return Object; }
	}
	return nullptr;
}

[[nodiscard]]
UObject* OutermostSupportedOuter(const UEdGraph& Graph)
{
	UObject* Found = nullptr;
	for (UObject* Outer = Graph.GetOuter(); Outer != nullptr; Outer = Outer->GetOuter())
	{
		if (FFormatter::IsAssetSupported(Outer)) { Found = Outer; }
	}
	return Found;
}
} // namespace CommandTargetPrivate
int32 ChooseGraphCommandTarget(const TConstArrayView<EGraphFocus> Focus)
{
	if (Focus.Num() == 1) { return 0; }
	int32 Focused = INDEX_NONE;
	for (int32 Index = 0; Index < Focus.Num(); ++Index)
	{
		if (Focus[Index] == EGraphFocus::Unfocused) { continue; }
		if (Focused != INDEX_NONE) { return INDEX_NONE; }
		Focused = Index;
	}
	return Focused;
}

TOptional<FGraphOwner> ResolveGraphOwner(const UEdGraph& Graph, const TConstArrayView<TWeakObjectPtr<UObject>> ToolbarObjects)
{
	if (UObject* Object = CommandTargetPrivate::FindToolbarObjectInChain(Graph, ToolbarObjects))
	{
		return FGraphOwner{ Object, EGraphOwnerSource::ToolbarObject };
	}
	if (UObject* Object = CommandTargetPrivate::OutermostSupportedOuter(Graph))
	{
		return FGraphOwner{ Object, EGraphOwnerSource::OuterChain };
	}
	return {};
}
} // namespace GraphFormatter
