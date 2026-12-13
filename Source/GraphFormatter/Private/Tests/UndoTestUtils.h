/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "Editor.h"
#include "Editor/Transactor.h"

namespace GraphFormatter::K2::Tests
{
[[nodiscard]]
inline const FTransaction* NewestUndoableTransaction()
{
	if (GEditor == nullptr || GEditor->Trans == nullptr) { return nullptr; }
	const UTransactor& Transactor = *GEditor->Trans;
	const int32 Index = Transactor.GetQueueLength() - 1 - Transactor.GetUndoCount();
	return Index >= 0 ? Transactor.GetTransaction(Index) : nullptr;
}

[[nodiscard]]
inline TOptional<FGuid> NewestUndoableTransactionId()
{
	const FTransaction* Transaction = NewestUndoableTransaction();
	if (Transaction == nullptr) { return {}; }
	return Transaction->GetId();
}

[[nodiscard]]
inline TOptional<FGuid> TransactionAddedSince(const TOptional<FGuid>& NewestBefore)
{
	const TOptional<FGuid> Newest = NewestUndoableTransactionId();
	if (!Newest.IsSet() || Newest == NewestBefore) { return {}; }
	return Newest;
}

[[nodiscard]]
inline int32 UndoQueueLength()
{ return GEditor != nullptr && GEditor->Trans != nullptr ? GEditor->Trans->GetQueueLength() : INDEX_NONE; }

enum class EUndoResult : uint8
{
	Undone,
	NotOwned
};

[[nodiscard]]
inline EUndoResult UndoIfNewest(const TOptional<FGuid>& Expected, const bool bKeepRedo = false)
{
	const FTransaction* Newest = NewestUndoableTransaction();
	// WHY: UTransBuffer::Undo steps past an expired entry and would undo the older entry below it.
	const bool bOwned = Expected.IsSet() && Newest != nullptr && Newest->GetId() == Expected.GetValue()
					 && !Newest->HasExpired();
	// WHY: without redo the undone entry leaves the queue, so a test leaves the Undo history as it found it.
	if (!bOwned || !GEditor->UndoTransaction(bKeepRedo)) { return EUndoResult::NotOwned; }
	return EUndoResult::Undone;
}
} // namespace GraphFormatter::K2::Tests
