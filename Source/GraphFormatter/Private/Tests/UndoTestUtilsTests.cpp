/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Tests/UndoTestUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace GraphFormatter::K2::Tests::UndoUtils
{
namespace
{
struct FTransientEdit
{
	TStrongObjectPtr<UEdGraph> Object;
	FGuid OriginalValue;
	FGuid EditedValue = FGuid::NewGuid();
	TOptional<FGuid> TransactionId;

	FTransientEdit()
	{
		const FString PackageName = FString::Printf(
			TEXT("/Temp/GraphFormatterUndoTestUtils/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
		);
		UPackage* Package = CreatePackage(*PackageName);
		Package->SetFlags(RF_Transient);
		Object.Reset(NewObject<UEdGraph>(Package, NAME_None, RF_Transactional | RF_Transient));
		OriginalValue = Object->GraphGuid;
		const TOptional<FGuid> NewestBefore = NewestUndoableTransactionId();
		{
			const FScopedTransaction Edit(FText::FromString(TEXT("GraphFormatter undo helper test edit")));
			Object->Modify();
			Object->GraphGuid = EditedValue;
		}
		TransactionId = TransactionAddedSince(NewestBefore);
	}
};
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUndoIfNewestKeepsOlderEditTest,
	"Project.Unit Tests.GraphFormatter.UndoTestUtils.UndoIfNewest.KeepsAnEditItDoesNotOwn",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FUndoIfNewestKeepsOlderEditTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	if (GEditor == nullptr || GEditor->Trans == nullptr || GEditor->IsTransactionActive())
	{
		AddError(TEXT("An idle editor transaction buffer is required."));
		return false;
	}
	const FTransientEdit Below;
	const FTransientEdit Top;
	if (!TestTrue(TEXT("both edits add an Undo entry"), Below.TransactionId.IsSet() && Top.TransactionId.IsSet()))
	{
		return false;
	}
	const int32 QueueBefore = UndoQueueLength();

	const TOptional<FGuid> Unset;
	TestEqual(TEXT("an unset ID owns nothing"), UndoIfNewest(Unset), EUndoResult::NotOwned);
	TestEqual(TEXT("an unknown ID owns nothing"), UndoIfNewest(TOptional<FGuid>(FGuid::NewGuid())), EUndoResult::NotOwned);
	TestEqual(TEXT("the ID of an entry below the top owns nothing"), UndoIfNewest(Below.TransactionId), EUndoResult::NotOwned);
	TestEqual(TEXT("the edit on top remains"), Top.Object->GraphGuid, Top.EditedValue);
	TestEqual(TEXT("the edit below remains"), Below.Object->GraphGuid, Below.EditedValue);
	TestEqual(TEXT("no Undo entry is removed"), UndoQueueLength(), QueueBefore);
	TestTrue(TEXT("the edit on top is still the newest Undo entry"), NewestUndoableTransactionId() == Top.TransactionId);

	TestEqual(TEXT("cleanup: the edit on top is undone"), UndoIfNewest(Top.TransactionId), EUndoResult::Undone);
	TestEqual(TEXT("cleanup: the edit below is undone"), UndoIfNewest(Below.TransactionId), EUndoResult::Undone);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUndoIfNewestUndoesOwnEntryTest,
	"Project.Unit Tests.GraphFormatter.UndoTestUtils.UndoIfNewest.UndoesItsOwnEntryOnce",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FUndoIfNewestUndoesOwnEntryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	if (GEditor == nullptr || GEditor->Trans == nullptr || GEditor->IsTransactionActive())
	{
		AddError(TEXT("An idle editor transaction buffer is required."));
		return false;
	}
	const FTransientEdit Edit;
	if (!TestTrue(TEXT("the edit adds the newest Undo entry"), Edit.TransactionId.IsSet())) { return false; }
	const int32 QueueBefore = UndoQueueLength();

	TestEqual(TEXT("the owner's ID undoes the newest entry"), UndoIfNewest(Edit.TransactionId), EUndoResult::Undone);
	TestEqual(TEXT("the edit is reverted"), Edit.Object->GraphGuid, Edit.OriginalValue);
	TestEqual(TEXT("the undone entry leaves the queue"), UndoQueueLength(), QueueBefore - 1);
	const TOptional<FGuid> NewestAfterUndo = NewestUndoableTransactionId();
	TestTrue(TEXT("the undone entry is no longer the newest"), NewestAfterUndo != Edit.TransactionId);

	TestEqual(TEXT("a second call with the same ID owns nothing"), UndoIfNewest(Edit.TransactionId), EUndoResult::NotOwned);
	TestEqual(TEXT("a second call removes no Undo entry"), UndoQueueLength(), QueueBefore - 1);
	TestTrue(TEXT("a second call leaves the newest entry in place"), NewestUndoableTransactionId() == NewestAfterUndo);
	return true;
}
} // namespace GraphFormatter::K2::Tests::UndoUtils

#endif
