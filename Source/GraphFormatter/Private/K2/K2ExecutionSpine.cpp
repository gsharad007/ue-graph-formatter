/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2ExecutionSpine.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_Knot.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
bool IsExecution(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

void CollectSuccessors(const UEdGraphPin& Output, TSet<const UEdGraphNode*>& OutNodes, TSet<const UEdGraphNode*>& Knots)
{
	for (const UEdGraphPin* Linked : Output.LinkedTo)
	{
		const UEdGraphNode* Node = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
		if (Node == nullptr) { continue; }
		if (!Node->IsA<UK2Node_Knot>())
		{
			OutNodes.Add(Node);
			continue;
		}
		bool bSeen = false;
		Knots.Add(Node, &bSeen);
		if (bSeen) { continue; }
		for (const UEdGraphPin* KnotPin : Node->Pins)
		{
			if (KnotPin != nullptr && KnotPin->Direction == EGPD_Output)
			{
				CollectSuccessors(*KnotPin, OutNodes, Knots);
			}
		}
	}
}

[[nodiscard]]
TSet<const UEdGraphNode*> Reach(const UEdGraphPin& Output, const UEdGraphNode& Origin)
{
	TSet<const UEdGraphNode*> Knots;
	TSet<const UEdGraphNode*> Frontier;
	CollectSuccessors(Output, Frontier, Knots);
	TSet<const UEdGraphNode*> Reached;
	TArray<const UEdGraphNode*> Stack = Frontier.Array();
	while (!Stack.IsEmpty())
	{
		const UEdGraphNode* Node = Stack.Pop(EAllowShrinking::No);
		if (Node == &Origin) { continue; }
		bool bSeen = false;
		Reached.Add(Node, &bSeen);
		if (bSeen) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsExecution(*Pin)) { continue; }
			TSet<const UEdGraphNode*> Next;
			CollectSuccessors(*Pin, Next, Knots);
			Stack.Append(Next.Array());
		}
	}
	return Reached;
}
} // namespace

const UEdGraphPin* FindSpineExecutionOutput(const UEdGraphNode& Node)
{
	TArray<const UEdGraphPin*> Outputs;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin != nullptr && Pin->Direction == EGPD_Output && IsExecution(*Pin) && !Pin->LinkedTo.IsEmpty())
		{
			Outputs.Add(Pin);
		}
	}
	if (Outputs.IsEmpty()) { return nullptr; }
	if (Outputs.Num() == 1 || Node.IsA<UK2Node_ExecutionSequence>()) { return Outputs[0]; }

	// Nodes shared by every arm count once for each, so the arm with the most of its own steps wins:
	// the longer arm of a merge, the continuing arm of an early exit.
	int32 Best = 0;
	int32 BestScore = TNumericLimits<int32>::Lowest();
	for (int32 Index = 0; Index < Outputs.Num(); ++Index)
	{
		const int32 Score = Reach(*Outputs[Index], Node).Num();
		if (Score > BestScore)
		{
			BestScore = Score;
			Best = Index;
		}
	}
	return Outputs[Best];
}

bool IsSpineExecutionPin(const UEdGraphPin& Pin)
{
	if (!IsExecution(Pin) || Pin.LinkedTo.IsEmpty()) { return false; }
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return false; }
	if (Pin.Direction == EGPD_Output) { return FindSpineExecutionOutput(*Node) == &Pin; }
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate != nullptr && Candidate->Direction == EGPD_Input && IsExecution(*Candidate)
			&& !Candidate->LinkedTo.IsEmpty())
		{
			return Candidate == &Pin;
		}
	}
	return false;
}
} // namespace GraphFormatter::K2
