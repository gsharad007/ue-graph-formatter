/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class UBlueprint;

namespace GraphFormatter::K2
{
/**
 * Duplicates a Blueprint for transient formatting or measurement under its own name, in a unique
 * transient package. Self-target call nodes print the owning Blueprint's name in their subtitle
 * ("Target is BPC Resource Carrier"), so a renamed copy draws those nodes at a different width:
 * BPC_ResourceCarrier.HandlePhysics measured 231 in the source, 196 as "GF_SizeCopy" and 340 as
 * "GFCorpus_BPC_ResourceCarrier". The copy is transient and not compiled.
 */
[[nodiscard]]
UBlueprint* DuplicateBlueprintKeepingName(UBlueprint& Source, const TCHAR* Purpose);
} // namespace GraphFormatter::K2
