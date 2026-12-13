/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class FMenuBuilder;
class FToolBarBuilder;
class FUICommandInfo;
class FUICommandList;

namespace GraphFormatter
{
enum class EToolbarScope : uint8
{
	BlueprintEditor,
	OtherGraphEditor,
};

enum class EOptionsMenu : uint8
{
	Format,
	Tidy,
};

class FMappedCommandLists
{
public:
	void Track(const TSharedRef<FUICommandList>& CommandList);
	void UnmapAll(TConstArrayView<TSharedPtr<FUICommandInfo>> Commands);

	[[nodiscard]]
	int32 NumTracked() const;

private:
	TArray<TWeakPtr<FUICommandList>> CommandLists;
};

[[nodiscard]]
EToolbarScope ToolbarScopeOf(TConstArrayView<UObject*> EditedObjects);

void FillFormatterToolbar(FToolBarBuilder& Builder, EToolbarScope Scope);

void FillOptionsMenu(FMenuBuilder& Builder, EOptionsMenu Menu);
} // namespace GraphFormatter
