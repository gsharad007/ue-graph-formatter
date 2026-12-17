// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2ExecutionSpine.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "GraphFormatterChoices.h"
#include "HAL/IConsoleManager.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_Knot.h"

namespace GraphFormatter::K2
{
namespace
{
TAutoConsoleVariable<int32> CVarLoopBodyStaysStraight(
	TEXT("GraphFormatter.Experiment.LoopBodyStaysStraight"),
	0,
	TEXT("A loop node (For Each, For, While, Map/Set For Each) whose body and Completed outputs are both wired ")
		TEXT("continues the main line with the body; Completed becomes a branch path below. 0 (default): the output that ")
			TEXT("reaches the most nodes continues the main line.")
);

enum class EStraightOutput : uint8
{
	MostNodes,
	FirstWired,
	FirstNotDeadEnd,
	FirstNotDeadEndUnlessShort,
	FirstUnlessShorterByTwo,
};

constexpr FGraphNamedChoice StraightOutputChoices[] = {
	{ TEXT("MostNodes"),                  static_cast<int32>(EStraightOutput::MostNodes)                  },
	{ TEXT("FirstWired"),                 static_cast<int32>(EStraightOutput::FirstWired)                 },
	{ TEXT("FirstNotDeadEnd"),            static_cast<int32>(EStraightOutput::FirstNotDeadEnd)            },
	{ TEXT("FirstNotDeadEndUnlessShort"), static_cast<int32>(EStraightOutput::FirstNotDeadEndUnlessShort) },
	{ TEXT("FirstUnlessShorterByTwo"),    static_cast<int32>(EStraightOutput::FirstUnlessShorterByTwo)    },
};
TAutoConsoleVariable<FString> CVarStraightOutputChoice(
	TEXT("GraphFormatter.Experiment.StraightOutputChoice"),
	TEXT("MostNodes"),
	TEXT("Which exec output of a Branch, Sequence or loop continues the main line. FirstWired: the first wired output ")
		TEXT("in pin order (Then 0, True, Loop Body), so an edit elsewhere in the graph cannot flip it. FirstNotDeadEnd: ")
			TEXT("the first output that is not a dead end (one node with no wired exec output, such as an early Return). ")
				TEXT("FirstNotDeadEndUnlessShort: as FirstNotDeadEnd, if that output also reaches at least half as many ")
					TEXT("nodes as the longest one; else the longest. FirstUnlessShorterByTwo: the first output, unless ")
						TEXT("another reaches at least 2 more nodes; then the longest. MostNodes (default): the output that ")
							TEXT("reaches the most nodes. Numbers 0-4 also work.")
);

[[nodiscard]]
const UEdGraphPin* FindLoopBodyOutput(TConstArrayView<const UEdGraphPin*> Outputs)
{
	static const FName LoopBody(TEXT("LoopBody"));
	static const FName Completed(TEXT("Completed"));
	static const FName CompletedPin(TEXT("CompletedPin"));
	const UEdGraphPin* Body = nullptr;
	bool bCompleted = false;
	bool bContainerLoop = false;
	for (const UEdGraphPin* Pin : Outputs)
	{
		bCompleted |= Pin->PinName == Completed || Pin->PinName == CompletedPin;
		bContainerLoop |= Pin->PinName == CompletedPin;
	}
	for (const UEdGraphPin* Pin : Outputs)
	{
		if (Pin->PinName == LoopBody || (bContainerLoop && Pin->PinName == UEdGraphSchema_K2::PN_Then)) { Body = Pin; }
	}
	return bCompleted ? Body : nullptr;
}
[[nodiscard]]
bool IsSpineExecPin(const UEdGraphPin& Pin)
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
			if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsSpineExecPin(*Pin)) { continue; }
			TSet<const UEdGraphNode*> Next;
			CollectSuccessors(*Pin, Next, Knots);
			Stack.Append(Next.Array());
		}
	}
	return Reached;
}

[[nodiscard]]
bool IsDeadEndArm(const TSet<const UEdGraphNode*>& Reached)
{
	for (const UEdGraphNode* Node : Reached)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin != nullptr && Pin->Direction == EGPD_Output && IsSpineExecPin(*Pin) && !Pin->LinkedTo.IsEmpty())
			{
				return false;
			}
		}
	}
	return true;
}

[[nodiscard]]
EStraightOutput ReadStraightOutputChoice()
{ return static_cast<EStraightOutput>(ReadChoiceSwitch(CVarStraightOutputChoice, StraightOutputChoices, 0)); }

[[nodiscard]]
TArray<const UEdGraphPin*> WiredExecOutputs(const UEdGraphNode& Node)
{
	TArray<const UEdGraphPin*> Outputs;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin != nullptr && Pin->Direction == EGPD_Output && IsSpineExecPin(*Pin) && !Pin->LinkedTo.IsEmpty())
		{
			Outputs.Add(Pin);
		}
	}
	return Outputs;
}

[[nodiscard]]
TArray<TSet<const UEdGraphNode*>> ReachOfEachOutput(TConstArrayView<const UEdGraphPin*> Outputs, const UEdGraphNode& Node)
{
	TArray<TSet<const UEdGraphNode*>> Arms;
	Arms.Reserve(Outputs.Num());
	for (const UEdGraphPin* Output : Outputs)
	{
		Arms.Add(Reach(*Output, Node));
	}
	return Arms;
}

[[nodiscard]]
int32 FirstLongestArm(TConstArrayView<TSet<const UEdGraphNode*>> Arms)
{
	int32 Longest = 0;
	for (int32 Index = 1; Index < Arms.Num(); ++Index)
	{
		if (Arms[Index].Num() > Arms[Longest].Num()) { Longest = Index; }
	}
	return Longest;
}

[[nodiscard]]
const UEdGraphPin* FirstNotDeadEnd(TConstArrayView<const UEdGraphPin*> Outputs, TConstArrayView<TSet<const UEdGraphNode*>> Arms)
{
	for (int32 Index = 0; Index < Outputs.Num(); ++Index)
	{
		if (!IsDeadEndArm(Arms[Index])) { return Outputs[Index]; }
	}
	return Outputs[0];
}

[[nodiscard]]
TArray<FSpineArm> SpineArmsOf(TConstArrayView<TSet<const UEdGraphNode*>> Arms)
{
	TArray<FSpineArm> SpineArms;
	SpineArms.Reserve(Arms.Num());
	for (const TSet<const UEdGraphNode*>& Arm : Arms)
	{
		SpineArms.Add(FSpineArm{ Arm.Num(), IsDeadEndArm(Arm) ? EArmEnd::DeadEnd : EArmEnd::Continues });
	}
	return SpineArms;
}

[[nodiscard]]
int32 FirstLongestSpineArm(TConstArrayView<FSpineArm> Arms)
{
	int32 Longest = 0;
	for (int32 Index = 1; Index < Arms.Num(); ++Index)
	{
		if (Arms[Index].ReachedNodes > Arms[Longest].ReachedNodes) { Longest = Index; }
	}
	return Longest;
}

[[nodiscard]]
const UEdGraphPin* FirstUnlessShorterByTwo(
	TConstArrayView<const UEdGraphPin*> Outputs, TConstArrayView<TSet<const UEdGraphNode*>> Arms
)
{
	constexpr int32 ClearlyLonger = 2;
	const int32 Longest = FirstLongestArm(Arms);
	return Arms[Longest].Num() >= Arms[0].Num() + ClearlyLonger ? Outputs[Longest] : Outputs[0];
}

[[nodiscard]]
const UEdGraphPin* ChooseStraightOutput(
	const EStraightOutput Choice, TConstArrayView<const UEdGraphPin*> Outputs, const UEdGraphNode& Node
)
{
	if (Choice == EStraightOutput::FirstWired) { return Outputs[0]; }
	const TArray<TSet<const UEdGraphNode*>> Arms = ReachOfEachOutput(Outputs, Node);
	switch (Choice)
	{
		case EStraightOutput::FirstNotDeadEnd:
			return FirstNotDeadEnd(Outputs, Arms);
		case EStraightOutput::FirstNotDeadEndUnlessShort:
			return Outputs[ChooseFirstNotDeadEndUnlessShortArm(SpineArmsOf(Arms))];
		case EStraightOutput::FirstUnlessShorterByTwo:
			return FirstUnlessShorterByTwo(Outputs, Arms);
		case EStraightOutput::MostNodes:
		case EStraightOutput::FirstWired:
			break;
	}
	return Outputs[FirstLongestArm(Arms)];
}
} // namespace

int32 ChooseFirstNotDeadEndUnlessShortArm(const TConstArrayView<FSpineArm> Arms)
{
	if (Arms.IsEmpty()) { return INDEX_NONE; }
	const auto IsLiveArm = [](const FSpineArm& Arm) { return Arm.End == EArmEnd::Continues; };
	const int32 FirstLive = Arms.IndexOfByPredicate(IsLiveArm);
	const int32 Candidate = FirstLive == INDEX_NONE ? 0 : FirstLive;
	const int32 Longest = FirstLongestSpineArm(Arms);
	const bool bAtLeastHalfAsLong = 2 * Arms[Candidate].ReachedNodes >= Arms[Longest].ReachedNodes;
	return bAtLeastHalfAsLong ? Candidate : Longest;
}

const UEdGraphPin* FindSpineExecutionOutput(const UEdGraphNode& Node)
{
	const TArray<const UEdGraphPin*> Outputs = WiredExecOutputs(Node);
	if (Outputs.IsEmpty()) { return nullptr; }
	if (Outputs.Num() == 1 || Node.IsA<UK2Node_ExecutionSequence>()) { return Outputs[0]; }
	if (CVarLoopBodyStaysStraight.GetValueOnAnyThread() != 0)
	{
		if (const UEdGraphPin* Body = FindLoopBodyOutput(Outputs)) { return Body; }
	}
	return ChooseStraightOutput(ReadStraightOutputChoice(), Outputs, Node);
}

bool IsSpineExecutionPin(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const bool bNeedsOutput = Node != nullptr && Pin.Direction == EGPD_Output && IsSpineExecPin(Pin) && !Pin.LinkedTo.IsEmpty();
	return IsSpineExecutionPin(Pin, bNeedsOutput ? FindSpineExecutionOutput(*Node) : nullptr);
}

bool IsSpineExecutionPin(const UEdGraphPin& Pin, const UEdGraphPin* SpineOutput)
{
	if (!IsSpineExecPin(Pin) || Pin.LinkedTo.IsEmpty()) { return false; }
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return false; }
	if (Pin.Direction == EGPD_Output) { return SpineOutput == &Pin; }
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate != nullptr && Candidate->Direction == EGPD_Input && IsSpineExecPin(*Candidate)
			&& !Candidate->LinkedTo.IsEmpty())
		{
			return Candidate == &Pin;
		}
	}
	return false;
}
} // namespace GraphFormatter::K2
