/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraph.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2
{
class FPackageDirtyState
{
public:
	explicit FPackageDirtyState(const UEdGraph& Graph)
		: Package(Graph.GetOutermost())
		, bWasDirty(Package != nullptr && Package->IsDirty())
	{
	}

	void RestoreAfterFailure() const
	{
		if (Package != nullptr && !bWasDirty) { Package->SetDirtyFlag(false); }
	}

private:
	UPackage* Package;
	bool bWasDirty;
};
} // namespace GraphFormatter::K2
