/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2InputWire.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "K2Node_CallFunction.h"
#include "K2Node_Knot.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2::InputWireTests
{
BEGIN_DEFINE_SPEC(
	FK2InputWireSpec,
	"Project.Unit Tests.GraphFormatter.K2.InputWires",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
UEdGraph* Graph{ nullptr };

UK2Node_CallFunction* AddCall(UClass* Library, const FName Function)
{
	FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
	UK2Node_CallFunction* Node = Creator.CreateNode(false);
	Node->SetFromFunction(Library->FindFunctionByName(Function));
	Creator.Finalize();
	return Node;
}

UK2Node_Knot* AddKnot()
{
	FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
	UK2Node_Knot* Knot = Creator.CreateNode(false);
	Creator.Finalize();
	return Knot;
}

static UEdGraphPin* FirstPin(UEdGraphNode& Node, const EEdGraphPinDirection Direction, const bool bExecution)
{
	for (UEdGraphPin* Pin : Node.Pins)
	{
		const bool bPinExecution = Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
		if (Pin->Direction == Direction && bPinExecution == bExecution && !Pin->bHidden) { return Pin; }
	}
	return nullptr;
}
END_DEFINE_SPEC(FK2InputWireSpec)

void FK2InputWireSpec::Define()
{
	BeforeEach(
		[this]()
		{
			const FString PackageName = FString::Printf(
				TEXT("/Temp/GraphFormatterInputWires/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
			);
			UPackage* Package = CreatePackage(*PackageName);
			Package->SetFlags(RF_Transient);
			UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(
				AActor::StaticClass(),
				Package,
				TEXT("BP_InputWires"),
				BPTYPE_Normal,
				UBlueprint::StaticClass(),
				UBlueprintGeneratedClass::StaticClass()
			);
			Blueprint->SetFlags(RF_Transient);
			Graph = Blueprint->UbergraphPages[0];
		}
	);

	It(TEXT("Given a pure node feeding a consumer then the data wire is an input wire"),
	   [this]()
	   {
		   UK2Node_CallFunction* Pure = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Add_IntInt"));
		   UK2Node_CallFunction* Consumer = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Multiply_IntInt"));
		   UEdGraphPin* Output = FirstPin(*Pure, EGPD_Output, false);
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, false);
		   if (!TestNotNull(TEXT("pure output"), Output) || !TestNotNull(TEXT("consumer input"), Input)) { return; }
		   TestTrue(TEXT("pure call is a stacked input source"), IsStackedInputSource(*Pure));
		   TestTrue(TEXT("pure output to consumer is an input wire"), IsInputWire(*Output, *Input));
	   });

	It(TEXT("Given an impure node output then the data wire is not an input wire"),
	   [this]()
	   {
		   UK2Node_CallFunction* Impure = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("LineTraceSingle"));
		   UK2Node_CallFunction* Print = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   UK2Node_CallFunction* Consumer = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Not_PreBool"));
		   UEdGraphPin* DataOut = FirstPin(*Impure, EGPD_Output, false);
		   UEdGraphPin* ExecOut = FirstPin(*Impure, EGPD_Output, true);
		   UEdGraphPin* ExecIn = FirstPin(*Print, EGPD_Input, true);
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, false);
		   if (!TestNotNull(TEXT("impure data out"), DataOut) || !TestNotNull(TEXT("impure exec out"), ExecOut)
			   || !TestNotNull(TEXT("print exec in"), ExecIn) || !TestNotNull(TEXT("consumer input"), Input))
		   {
			   return;
		   }
		   TestFalse(TEXT("an exec node is not a stacked input source"), IsStackedInputSource(*Impure));
		   TestFalse(TEXT("an impure data output is not an input wire"), IsInputWire(*DataOut, *Input));
		   TestFalse(TEXT("an execution wire is never an input wire"), IsInputWire(*ExecOut, *ExecIn));
	   });

	It(TEXT("Given a pure node feeding a Target pin then only that wire is a Target input wire"),
	   [this]()
	   {
		   UK2Node_CallFunction* Pure = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Add_IntInt"));
		   UK2Node_CallFunction* Member = AddCall(AActor::StaticClass(), TEXT("K2_GetActorLocation"));
		   UK2Node_CallFunction* Math = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Multiply_IntInt"));
		   UEdGraphPin* Output = FirstPin(*Pure, EGPD_Output, false);
		   UEdGraphPin* Target = Member->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
		   UEdGraphPin* Ordinary = FirstPin(*Math, EGPD_Input, false);
		   if (!TestNotNull(TEXT("pure output"), Output) || !TestNotNull(TEXT("Target pin"), Target)
			   || !TestNotNull(TEXT("ordinary input"), Ordinary))
		   {
			   return;
		   }
		   TestTrue(TEXT("pure output to a Target pin is a Target input wire"), IsTargetInputWire(*Output, *Target));
		   TestFalse(TEXT("pure output to an ordinary pin is not"), IsTargetInputWire(*Output, *Ordinary));
		   UK2Node_CallFunction* Impure = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("LineTraceSingle"));
		   UEdGraphPin* ImpureOut = FirstPin(*Impure, EGPD_Output, false);
		   if (!TestNotNull(TEXT("impure data out"), ImpureOut)) { return; }
		   TestFalse(TEXT("an impure output to a Target pin is not"), IsTargetInputWire(*ImpureOut, *Target));
	   });

	It(TEXT("Given a reroute then it is not a stacked input source"),
	   [this]()
	   {
		   UK2Node_Knot* Knot = AddKnot();
		   UK2Node_CallFunction* Consumer = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Multiply_IntInt"));
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, false);
		   if (!TestNotNull(TEXT("consumer input"), Input)) { return; }
		   TestFalse(TEXT("a knot is not a stacked input source"), IsStackedInputSource(*Knot));
		   TestFalse(TEXT("a knot output is not an input wire"), IsInputWire(*Knot->GetOutputPin(), *Input));
	   });
}
} // namespace GraphFormatter::K2::InputWireTests

#endif
