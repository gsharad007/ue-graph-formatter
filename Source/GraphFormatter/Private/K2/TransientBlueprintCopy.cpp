/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/TransientBlueprintCopy.h"

#include "EdGraph/EdGraph.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Engine/Blueprint.h"
#include "Misc/Guid.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2
{
namespace TransientBlueprintCopyPrivate
{
// WHY: UEditorEngine::CreateTrans (EditorServer.cpp) uses 256 MB when Undo.UndoBufferSize is not configured.
constexpr SIZE_T IsolatedUndoBufferBytes = SIZE_T{ 256 } * 1024 * 1024;

[[nodiscard]]
EUndoIsolation CanIsolateUndo()
{
	if (GEditor == nullptr || GEditor->Trans == nullptr) { return EUndoIsolation::NoEditorHistory; }
	const bool bIdle = IsInGameThread() && !GIsTransacting && !GEditor->IsTransactionActive();
	return bIdle ? EUndoIsolation::Isolated : EUndoIsolation::Unavailable;
}

[[nodiscard]]
TArray<UEdGraph*> FindGraphsAtPath(UBlueprint& Copy, const UClass& GraphClass, const FString& RelativePath)
{
	TArray<UEdGraph*> Graphs;
	Copy.GetAllGraphs(Graphs);
	TArray<UEdGraph*> Matches;
	for (UEdGraph* Candidate : Graphs)
	{
		if (Candidate != nullptr && Candidate->GetClass() == &GraphClass && Candidate->GetPathName(&Copy) == RelativePath)
		{
			Matches.AddUnique(Candidate);
		}
	}
	return Matches;
}
} // namespace TransientBlueprintCopyPrivate

UBlueprint* DuplicateBlueprintKeepingName(UBlueprint& Source, const TCHAR* Purpose)
{
	const FString PackageName =
		FString::Printf(TEXT("/Temp/GraphFormatter/%s_%s"), Purpose, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	UPackage* Package = CreatePackage(*PackageName);
	if (Package == nullptr) { return nullptr; }
	Package->SetFlags(RF_Transient);
	UBlueprint* Copy = nullptr;
	{
		FGuardValue_Bitfield(Source.bDuplicatingReadOnly, true);
		Copy = DuplicateObject<UBlueprint>(&Source, Package, Source.GetFName());
	}
	if (Copy == nullptr) { return nullptr; }
	Copy->ClearFlags(RF_Public | RF_Standalone);
	Copy->SetFlags(RF_Transient | RF_Transactional);
	return Copy;
}

TValueOrError<UEdGraph*, FString> FindCopiedGraph(UBlueprint& Copy, const UBlueprint& Source, const UEdGraph& SourceGraph)
{
	if (!SourceGraph.IsIn(&Source))
	{
		return MakeError(
			FString::Printf(TEXT("Graph '%s' is not part of '%s'."), *SourceGraph.GetPathName(), *Source.GetName())
		);
	}
	const FString RelativePath = SourceGraph.GetPathName(&Source);
	const TArray<UEdGraph*> Matches =
		TransientBlueprintCopyPrivate::FindGraphsAtPath(Copy, *SourceGraph.GetClass(), RelativePath);
	if (Matches.Num() == 1) { return MakeValue(Matches[0]); }
	return MakeError(
		FString::Printf(TEXT("The copy has %d graphs at '%s'; exactly one is required."), Matches.Num(), *RelativePath)
	);
}

FScopedIsolatedUndoBuffer::FScopedIsolatedUndoBuffer()
	: Isolation(TransientBlueprintCopyPrivate::CanIsolateUndo())
{
	if (Isolation != EUndoIsolation::Isolated) { return; }
	UTransBuffer* Buffer = NewObject<UTransBuffer>(GetTransientPackage(), NAME_None, RF_Transient);
	Buffer->Initialize(TransientBlueprintCopyPrivate::IsolatedUndoBufferBytes);
	Original.Reset(GEditor->Trans.Get());
	Isolated.Reset(Buffer);
	GEditor->Trans = Buffer;
}

FScopedIsolatedUndoBuffer::~FScopedIsolatedUndoBuffer()
{
	if (Isolation != EUndoIsolation::Isolated || GEditor == nullptr) { return; }
	ensureMsgf(!Isolated->IsActive(), TEXT("A transaction was still open when the isolated Undo buffer was restored."));
	GEditor->Trans = Original.Get();
}

EUndoIsolation FScopedIsolatedUndoBuffer::GetIsolation() const noexcept { return Isolation; }
} // namespace GraphFormatter::K2
