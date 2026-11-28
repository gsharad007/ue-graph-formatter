/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/TransientBlueprintCopy.h"

#include "Engine/Blueprint.h"
#include "Misc/Guid.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2
{
UBlueprint* DuplicateBlueprintKeepingName(UBlueprint& Source, const TCHAR* Purpose)
{
	const FString PackageName =
		FString::Printf(TEXT("/Temp/GraphFormatter/%s_%s"), Purpose, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	UPackage* Package = CreatePackage(*PackageName);
	if (Package == nullptr) { return nullptr; }
	Package->SetFlags(RF_Transient);
	UBlueprint* Copy = nullptr;
	{
		// UE's Blueprint merge tool uses this guard for read-only transient copies: no compile,
		// and self-typed nodes keep a valid Blueprint context.
		FGuardValue_Bitfield(Source.bDuplicatingReadOnly, true);
		Copy = DuplicateObject<UBlueprint>(&Source, Package, Source.GetFName());
	}
	if (Copy == nullptr) { return nullptr; }
	Copy->ClearFlags(RF_Public | RF_Standalone);
	Copy->SetFlags(RF_Transient | RF_Transactional);
	return Copy;
}
} // namespace GraphFormatter::K2
