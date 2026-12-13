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
#include "K2/K2GraphFormatter.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Knot.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetStringLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2::InputWireTests
{
enum class EPinKind : uint8
{
	Data,
	Execution,
};

namespace
{
[[nodiscard]]
UEdGraph* MakeTransientEventGraph(const TCHAR* Folder)
{
	const FString PackageName =
		FString::Printf(TEXT("/Temp/%s/P_%s"), Folder, *FGuid::NewGuid().ToString(EGuidFormats::Digits));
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
	return Blueprint->UbergraphPages[0];
}

[[nodiscard]]
UK2Node_CallFunction* AddCallTo(UEdGraph& Graph, UClass* Library, const FName Function)
{
	FGraphNodeCreator<UK2Node_CallFunction> Creator(Graph);
	UK2Node_CallFunction* Node = Creator.CreateNode(false);
	Node->SetFromFunction(Library->FindFunctionByName(Function));
	Creator.Finalize();
	return Node;
}
} // namespace

BEGIN_DEFINE_SPEC(
	FK2InputWireSpec,
	"Project.Unit Tests.GraphFormatter.K2.InputWires",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
UEdGraph* Graph{ nullptr };

UK2Node_CallFunction* AddCall(UClass* Library, const FName Function) { return AddCallTo(*Graph, Library, Function); }

void Link(UEdGraphNode& From, const FName Output, UEdGraphNode& To, const FName Input)
{
	UEdGraphPin* OutputPin = From.FindPin(Output, EGPD_Output);
	UEdGraphPin* InputPin = To.FindPin(Input, EGPD_Input);
	TestTrue(
		*FString::Printf(TEXT("%s links to %s"), *Output.ToString(), *Input.ToString()),
		OutputPin != nullptr && InputPin != nullptr && Graph->GetSchema()->TryCreateConnection(OutputPin, InputPin)
	);
}

UK2Node_Knot* AddKnot()
{
	FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
	UK2Node_Knot* Knot = Creator.CreateNode(false);
	Creator.Finalize();
	return Knot;
}

static UEdGraphPin* FirstPin(UEdGraphNode& Node, const EEdGraphPinDirection Direction, const EPinKind PinKind)
{
	for (UEdGraphPin* Pin : Node.Pins)
	{
		const bool bPinExecution = Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
		if (Pin->Direction == Direction && bPinExecution == (PinKind == EPinKind::Execution) && !Pin->bHidden)
		{
			return Pin;
		}
	}
	return nullptr;
}
END_DEFINE_SPEC(FK2InputWireSpec)

void FK2InputWireSpec::Define()
{
	BeforeEach([this]() { Graph = MakeTransientEventGraph(TEXT("GraphFormatterInputWires")); });

	It(TEXT("Given a pure node feeding a consumer then the data wire is an input wire"),
	   [this]()
	   {
		   UK2Node_CallFunction* Pure = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Add_IntInt"));
		   UK2Node_CallFunction* Consumer = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Multiply_IntInt"));
		   UEdGraphPin* Output = FirstPin(*Pure, EGPD_Output, EPinKind::Data);
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, EPinKind::Data);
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
		   UEdGraphPin* DataOut = FirstPin(*Impure, EGPD_Output, EPinKind::Data);
		   UEdGraphPin* ExecOut = FirstPin(*Impure, EGPD_Output, EPinKind::Execution);
		   UEdGraphPin* ExecIn = FirstPin(*Print, EGPD_Input, EPinKind::Execution);
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, EPinKind::Data);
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
		   UEdGraphPin* Output = FirstPin(*Pure, EGPD_Output, EPinKind::Data);
		   UEdGraphPin* Target = Member->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
		   UEdGraphPin* Ordinary = FirstPin(*Math, EGPD_Input, EPinKind::Data);
		   if (!TestNotNull(TEXT("pure output"), Output) || !TestNotNull(TEXT("Target pin"), Target)
			   || !TestNotNull(TEXT("ordinary input"), Ordinary))
		   {
			   return;
		   }
		   TestTrue(TEXT("pure output to a Target pin is a Target input wire"), IsTargetInputWire(*Output, *Target));
		   TestFalse(TEXT("pure output to an ordinary pin is not"), IsTargetInputWire(*Output, *Ordinary));
		   UK2Node_CallFunction* Impure = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("LineTraceSingle"));
		   UEdGraphPin* ImpureOut = FirstPin(*Impure, EGPD_Output, EPinKind::Data);
		   if (!TestNotNull(TEXT("impure data out"), ImpureOut)) { return; }
		   TestFalse(TEXT("an impure output to a Target pin is not"), IsTargetInputWire(*ImpureOut, *Target));
	   });

	It(TEXT("Given a reroute then it is not a stacked input source"),
	   [this]()
	   {
		   UK2Node_Knot* Knot = AddKnot();
		   UK2Node_CallFunction* Consumer = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Multiply_IntInt"));
		   UEdGraphPin* Input = FirstPin(*Consumer, EGPD_Input, EPinKind::Data);
		   if (!TestNotNull(TEXT("consumer input"), Input)) { return; }
		   TestFalse(TEXT("a knot is not a stacked input source"), IsStackedInputSource(*Knot));
		   TestFalse(TEXT("a knot output is not an input wire"), IsInputWire(*Knot->GetOutputPin(), *Input));
	   });

	It(TEXT("Given two pure nodes feeding different readers then they are separate input stacks"),
	   [this]()
	   {
		   UK2Node_CallFunction* FirstValue = AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"));
		   UK2Node_CallFunction* SecondValue = AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"));
		   UK2Node_CallFunction* FirstReader = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   UK2Node_CallFunction* SecondReader = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   Link(*FirstValue, UEdGraphSchema_K2::PN_ReturnValue, *FirstReader, TEXT("InString"));
		   Link(*SecondValue, UEdGraphSchema_K2::PN_ReturnValue, *SecondReader, TEXT("InString"));
		   TestTrue(
			   TEXT("inputs of different readers are not one stack"),
			   InputStackRelation(*FirstValue, *SecondValue) == EInputStackRelation::Separate
		   );
	   });

	It(TEXT("Given two pure nodes feeding one reader then they share its input stack"),
	   [this]()
	   {
		   UK2Node_CallFunction* Text = AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"));
		   UK2Node_CallFunction* Flag = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Not_PreBool"));
		   UK2Node_CallFunction* Reader = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   Link(*Text, UEdGraphSchema_K2::PN_ReturnValue, *Reader, TEXT("InString"));
		   Link(*Flag, UEdGraphSchema_K2::PN_ReturnValue, *Reader, TEXT("bPrintToScreen"));
		   TestTrue(
			   TEXT("inputs of one reader are one stack"), InputStackRelation(*Text, *Flag) == EInputStackRelation::Shared
		   );
	   });

	It(TEXT("Given a pure node feeding another input then both share the reader's input stack"),
	   [this]()
	   {
		   UK2Node_CallFunction* Sum = AddCall(UKismetMathLibrary::StaticClass(), TEXT("Add_IntInt"));
		   UK2Node_CallFunction* Text = AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"));
		   UK2Node_CallFunction* Reader = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   Link(*Sum, UEdGraphSchema_K2::PN_ReturnValue, *Text, TEXT("InInt"));
		   Link(*Text, UEdGraphSchema_K2::PN_ReturnValue, *Reader, TEXT("InString"));
		   TestTrue(
			   TEXT("an input of an input is in the same stack"), InputStackRelation(*Sum, *Text) == EInputStackRelation::Shared
		   );
	   });

	It(TEXT("Given a pure node and an execution node then they are separate input stacks"),
	   [this]()
	   {
		   UK2Node_CallFunction* Text = AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"));
		   UK2Node_CallFunction* Reader = AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"));
		   Link(*Text, UEdGraphSchema_K2::PN_ReturnValue, *Reader, TEXT("InString"));
		   TestTrue(
			   TEXT("a reader is not in its own input stack"),
			   InputStackRelation(*Text, *Reader) == EInputStackRelation::Separate
		   );
	   });
}

BEGIN_DEFINE_SPEC(
	FK2ExecutionRootSpec,
	"Project.Unit Tests.GraphFormatter.K2.ExecutionRoots",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
UEdGraph* Graph{ nullptr };

UK2Node_CustomEvent* AddCustomEventNode(const TCHAR* Name) const
{
	FGraphNodeCreator<UK2Node_CustomEvent> Creator(*Graph);
	UK2Node_CustomEvent* Node = Creator.CreateNode(false);
	Node->CustomFunctionName = Name;
	Creator.Finalize();
	return Node;
}

UK2Node_CallFunction* AddPrint() const
{ return AddCallTo(*Graph, UKismetSystemLibrary::StaticClass(), TEXT("PrintString")); }

void ExpectRoot(const TCHAR* What, const UEdGraphNode& Node, const EExecutionRootKind Expected)
{ TestTrue(What, ClassifyExecutionRoot(Node) == Expected); }
END_DEFINE_SPEC(FK2ExecutionRootSpec)

void FK2ExecutionRootSpec::Define()
{
	BeforeEach([this]() { Graph = MakeTransientEventGraph(TEXT("GraphFormatterExecutionRoots")); });

	It(TEXT("Given an event with a linked call when classified then only the event is a root"),
	   [this]()
	   {
		   UK2Node_CustomEvent* Start = AddCustomEventNode(TEXT("Start"));
		   UK2Node_CallFunction* Print = AddPrint();
		   UEdGraphPin* Then = Start->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
		   UEdGraphPin* Execute = Print->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
		   TestTrue(
			   TEXT("the event drives the call"),
			   Then != nullptr && Execute != nullptr && Graph->GetSchema()->TryCreateConnection(Then, Execute)
		   );
		   ExpectRoot(TEXT("an event is a root"), *Start, EExecutionRootKind::Root);
		   ExpectRoot(TEXT("a call fed by an event is not a root"), *Print, EExecutionRootKind::NotRoot);
	   });

	It(TEXT("Given a call with no linked execution input when classified then it is a root"),
	   [this]() { ExpectRoot(TEXT("an unfed call is a root"), *AddPrint(), EExecutionRootKind::Root); });

	It(TEXT("Given a pure node when classified then it is not a root"),
	   [this]()
	   {
		   ExpectRoot(
			   TEXT("a node without execution pins is not a root"),
			   *AddCallTo(*Graph, UKismetMathLibrary::StaticClass(), TEXT("Add_IntInt")),
			   EExecutionRootKind::NotRoot
		   );
	   });
}
} // namespace GraphFormatter::K2::InputWireTests

#endif
