// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UEdGraph;

namespace GraphFormatter
{
enum class EGraphFocus : uint8
{
	Unfocused,
	Focused,
};

enum class EGraphOwnerSource : uint8
{
	ToolbarObject,
	OuterChain,
};

struct FGraphOwner
{
	UObject* Object = nullptr;
	EGraphOwnerSource Source = EGraphOwnerSource::ToolbarObject;
};

[[nodiscard]]
int32 ChooseGraphCommandTarget(TConstArrayView<EGraphFocus> Focus);

[[nodiscard]]
TOptional<FGraphOwner> ResolveGraphOwner(const UEdGraph& Graph, TConstArrayView<TWeakObjectPtr<UObject>> ToolbarObjects);
} // namespace GraphFormatter
