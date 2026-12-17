// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/ValueOrError.h"
#include "UObject/StrongObjectPtr.h"

class UBlueprint;
class UEdGraph;
class UTransactor;

namespace GraphFormatter::K2
{
[[nodiscard]]
UBlueprint* DuplicateBlueprintKeepingName(UBlueprint& Source, const TCHAR* Purpose);

[[nodiscard]]
TValueOrError<UEdGraph*, FString> FindCopiedGraph(UBlueprint& Copy, const UBlueprint& Source, const UEdGraph& SourceGraph);

enum class EUndoIsolation : uint8
{
	Isolated,
	NoEditorHistory,
	Unavailable,
};

class FScopedIsolatedUndoBuffer final
{
public:
	FScopedIsolatedUndoBuffer();
	~FScopedIsolatedUndoBuffer();
	FScopedIsolatedUndoBuffer(const FScopedIsolatedUndoBuffer&) = delete;
	FScopedIsolatedUndoBuffer& operator=(const FScopedIsolatedUndoBuffer&) = delete;

	[[nodiscard]]
	EUndoIsolation GetIsolation() const noexcept;

private:
	EUndoIsolation Isolation = EUndoIsolation::Unavailable;
	TStrongObjectPtr<UTransactor> Original;
	TStrongObjectPtr<UTransactor> Isolated;
};
} // namespace GraphFormatter::K2
