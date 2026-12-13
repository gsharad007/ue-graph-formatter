/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "Templates/ValueOrError.h"

class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;
class UEdGraphSchema;
class UK2Node_Knot;

namespace GraphFormatter::K2
{
class FK2RerouteCleanup
{
public:
	void Find(const UEdGraph& Graph, const TSet<UEdGraphNode*>& Scope);

	[[nodiscard]]
	bool IsEmpty() const
	{ return Knots.IsEmpty(); }

	[[nodiscard]]
	const TArray<UK2Node_Knot*>& GetKnots() const
	{ return Knots; }

	[[nodiscard]]
	TValueOrError<void, FString> Apply(UEdGraph& Graph);

	void Restore(UEdGraph& Graph) const;

	void Commit() const;

private:
	struct FNet
	{
		TArray<UK2Node_Knot*> Knots;
		UEdGraphPin* Source = nullptr;
		TArray<UEdGraphPin*> Readers;
	};

	enum class ENetRemoval : uint8
	{
		Removable,
		Kept,
	};

	struct FGatheredNet
	{
		FNet Net;
		TArray<UEdGraphPin*> Sources;
		ENetRemoval Removal = ENetRemoval::Removable;
	};

	[[nodiscard]]
	static FGatheredNet GatherNet(UK2Node_Knot& Start, const TSet<UEdGraphNode*>& Scope, TSet<const UK2Node_Knot*>& Visited);
	static void GatherLinks(
		const UEdGraphPin& Pin,
		const TSet<UEdGraphNode*>& Scope,
		TSet<const UK2Node_Knot*>& Visited,
		TArray<UK2Node_Knot*>& Pending,
		FGatheredNet& Gathered
	);
	[[nodiscard]]
	static TOptional<FNet> RemovableNet(FGatheredNet Gathered, const UEdGraphSchema& Schema);
	void SaveState(UEdGraph& Graph);
	void SavePinLinks(UEdGraphPin* Pin, TSet<UEdGraphPin*>& SavedPins, TSet<UEdGraphNode*>& ModifiedNodes);
	void RelinkNets() const;
	[[nodiscard]]
	TOptional<FString> VerifyAndRemoveKnots(UEdGraph& Graph) const;
	[[nodiscard]]
	static TOptional<FString> UnverifiedLink(const FNet& Net);

	TArray<FNet> Nets;
	TArray<UK2Node_Knot*> Knots;
	TArray<TObjectPtr<UEdGraphNode>> SavedNodes;
	TArray<TPair<UEdGraphPin*, TArray<UEdGraphPin*>>> SavedLinks;
};
} // namespace GraphFormatter::K2
