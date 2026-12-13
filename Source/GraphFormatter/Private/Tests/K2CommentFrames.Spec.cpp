/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2CommentFrames.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "GraphFormattingStyle.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2GraphFormatter.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2::CommentFrameTests
{
namespace
{
constexpr double Padding = 64.0;
constexpr double Grid = 16.0;
constexpr double Cell = 128.0;
constexpr FCommentFrameSpacing Spacing{ Padding, Grid, Cell };

const FVector2D CommentSize(640.0, 384.0);

[[nodiscard]]
FBox2D Box(const double Left, const double Top, const double Right, const double Bottom)
{ return FBox2D(FVector2D(Left, Top), FVector2D(Right, Bottom)); }
} // namespace

BEGIN_DEFINE_SPEC(
	FK2CommentFramesSpec,
	"Project.Unit Tests.GraphFormatter.K2.CommentFrames",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
END_DEFINE_SPEC(FK2CommentFramesSpec)

void FK2CommentFramesSpec::Define()
{
	It(TEXT("Given member boxes when framed then the box is padded and snapped outward to the grid"),
	   [this]()
	   {
		   const FBox2D Frame = MakeCommentFrame({ Box(3.0, 5.0, 200.0, 908.0) }, Padding, Grid);
		   TestEqual(TEXT("left"), Frame.Min.X, -64.0);
		   TestEqual(TEXT("top"), Frame.Min.Y, -64.0);
		   TestEqual(TEXT("right"), Frame.Max.X, 272.0);
		   TestEqual(TEXT("bottom"), Frame.Max.Y, 976.0);
	   });

	It(TEXT("Given a reroute below its comment's nodes when the next comment starts below then everything from that box down moves one cell"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(100.0, 180.0, 142.0, 204.0),
										  Box(0.0, 312.0, 200.0, 412.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 }
		   };
		   const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(Nodes, Groups, Spacing);
		   if (!TestTrue(TEXT("a shift is found"), Shift.IsSet())) { return; }
		   TestEqual(TEXT("the line is the lower box's top"), Shift->Line, 240.0);
		   TestEqual(TEXT("one cell"), Shift->Delta, Cell);
		   TArray<FBox2D> Moved = Nodes;
		   Moved[2] = Moved[2].ShiftBy(FVector2D(0.0, Shift->Delta));
		   TestFalse(TEXT("after the shift the boxes are apart"), FindCommentFrameShift(Moved, Groups, Spacing).IsSet());
	   });

	It(TEXT("Given member boxes apart but snapped boxes overlapping when checked then a shift is found"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 908.0), Box(0.0, 1039.0, 200.0, 1100.0) };
		   TestTrue(TEXT("a shift is found"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Spacing).IsSet());
	   });

	It(TEXT("Given boxes that only touch when checked then a shift is found"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0), Box(0.0, 192.0, 192.0, 256.0) };
		   TestTrue(TEXT("a shift is found"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Spacing).IsSet());
	   });

	It(TEXT("Given boxes one grid step apart when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0), Box(0.0, 208.0, 192.0, 272.0) };
		   TestFalse(TEXT("no shift"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Spacing).IsSet());
	   });

	It(TEXT("Given nested comments when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0), Box(0.0, 128.0, 192.0, 192.0) };
		   TestFalse(
			   TEXT("no shift"),
			   FindCommentFrameShift(
				   Nodes,
				   {
					   { 0, 1 },
                       { 1 }
           },
				   Spacing
			   )
				   .IsSet()
		   );
	   });

	It(TEXT("Given comments whose members interleave vertically when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0),
										  Box(600.0, 300.0, 792.0, 364.0),
										  Box(0.0, 200.0, 192.0, 264.0) };
		   TestFalse(
			   TEXT("no shift"),
			   FindCommentFrameShift(
				   Nodes,
				   {
					   { 0, 1 },
                       { 2 }
           },
				   Spacing
			   )
				   .IsSet()
		   );
	   });

	It(TEXT("Given two overlapping pairs when checked then the higher pair is resolved first"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0),
										  Box(0.0, 192.0, 192.0, 256.0),
										  Box(0.0, 384.0, 192.0, 448.0) };
		   const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(Nodes, { { 2 }, { 1 }, { 0 } }, Spacing);
		   if (!TestTrue(TEXT("a shift is found"), Shift.IsSet())) { return; }
		   TestEqual(TEXT("the line is the middle box's top"), Shift->Line, 128.0);
	   });

	It(TEXT("Given two member slices with a non-member between them when split then the comment becomes two slices"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(0.0, 600.0, 200.0, 700.0),
										  Box(0.0, 300.0, 200.0, 400.0) };
		   const TArray<TArray<int32>> Slices = SplitCommentSlices(
			   Nodes, { EEnclosureCounting::Count, EEnclosureCounting::Count, EEnclosureCounting::Count }, { 0, 1 }, Spacing
		   );
		   if (!TestEqual(TEXT("two slices"), Slices.Num(), 2)) { return; }
		   TestTrue(TEXT("top slice"), Slices[0] == TArray<int32>{ 0 });
		   TestTrue(TEXT("bottom slice"), Slices[1] == TArray<int32>{ 1 });
	   });

	It(TEXT("Given two member slices with nothing counted between them when split then the comment stays whole"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(0.0, 600.0, 200.0, 700.0),
										  Box(0.0, 300.0, 200.0, 400.0) };
		   TestEqual(
			   TEXT("one slice"),
			   SplitCommentSlices(
				   Nodes, { EEnclosureCounting::Count, EEnclosureCounting::Count, EEnclosureCounting::Ignore }, { 0, 1 }, Spacing
			   )
				   .Num(),
			   1
		   );
	   });

	It(TEXT("Given a reroute stretching a comment into the next comment on the same row then the right comment and the nodes after it move right one cell"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0),
										  Box(800.0, 0.0, 1000.0, 100.0) };
		   const TArray<int32> Bands = { 0, 0, 0, 0 };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 }
		   };
		   TestFalse(TEXT("no down shift"), FindCommentFrameShift(Nodes, Groups, Spacing).IsSet());
		   const TOptional<FCommentFrameSideShift> Side = FindCommentFrameSideShift(Nodes, Bands, Groups, Spacing);
		   if (!TestTrue(TEXT("a side shift is found"), Side.IsSet())) { return; }
		   TestEqual(TEXT("the line is the right box's left edge"), Side->Line, 336.0);
		   TestEqual(TEXT("one cell"), Side->Delta, Cell);
		   TestTrue(TEXT("the right comment and the node after it move"), Side->MovedNodes == TArray<int32>{ 2, 3 });
		   TArray<FBox2D> Moved = Nodes;
		   for (const int32 Node : Side->MovedNodes)
		   {
			   Moved[Node] = Moved[Node].ShiftBy(FVector2D(Side->Delta, 0.0));
		   }
		   TestFalse(
			   TEXT("after the shift the boxes are apart"), FindCommentFrameSideShift(Moved, Bands, Groups, Spacing).IsSet()
		   );
	   });

	It(TEXT("Given a left comment member right of the cut when shifted sideways then that member stays"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(450.0, 200.0, 500.0, 300.0),
										  Box(400.0, 0.0, 600.0, 100.0) };
		   const TOptional<FCommentFrameSideShift> Side = FindCommentFrameSideShift(
			   Nodes,
			   {
				   0, 0, 0
           },
			   { { 0, 1 }, { 2 } },
			   Spacing
		   );
		   if (!TestTrue(TEXT("a side shift is found"), Side.IsSet())) { return; }
		   TestEqual(TEXT("two cells clear the left box at 576"), Side->Delta, 2.0 * Cell);
		   TestTrue(TEXT("only the right comment moves"), Side->MovedNodes == TArray<int32>{ 2 });
	   });

	It(TEXT("Given a moved node that would land on a node outside the rows when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0),
										  Box(400.0, 150.0, 600.0, 400.0),
										  Box(650.0, 300.0, 850.0, 400.0) };
		   TestFalse(
			   TEXT("no side shift"),
			   FindCommentFrameSideShift(
				   Nodes,
				   {
					   0, 0, 0, 1, 1
           },
				   { { 0, 1 }, { 2 } },
				   Spacing
			   )
				   .IsSet()
		   );
	   });

	It(TEXT("Given a third comment with members on both sides of the cut when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0),
										  Box(1000.0, 0.0, 1200.0, 100.0),
										  Box(1000.0, 400.0, 1200.0, 500.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 },
               { 3, 4 }
		   };
		   TestFalse(TEXT("no side shift"), FindCommentFrameSideShift(Nodes, { 0, 0, 0, 0, 1 }, Groups, Spacing).IsSet());
	   });

	It(TEXT("Given a third comment lower in the same graph piece across the cut when shifted sideways then only the rows of the two boxes move"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0),
										  Box(0.0, 400.0, 200.0, 500.0),
										  Box(1000.0, 400.0, 1200.0, 500.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 },
               { 3, 4 }
		   };
		   const TOptional<FCommentFrameSideShift> Side =
			   FindCommentFrameSideShift(Nodes, { 0, 0, 0, 0, 0 }, Groups, Spacing);
		   if (!TestTrue(TEXT("a side shift is found"), Side.IsSet())) { return; }
		   TestTrue(TEXT("only the right comment moves"), Side->MovedNodes == TArray<int32>{ 2 });
		   TestEqual(TEXT("the rows end at the boxes' bottom"), Side->BandBottom, 176.0);
	   });

	It(TEXT("Given a parent comment around both comments when shifted sideways then the shift is still found"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 },
               { 0, 1, 2 }
		   };
		   TestTrue(TEXT("a side shift is found"), FindCommentFrameSideShift(Nodes, { 0, 0, 0 }, Groups, Spacing).IsSet());
	   });

	It(TEXT("Given a third comment sharing one member with each comment of the pair when checked then nothing moves"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 },
               { 1, 2 }
		   };
		   TestFalse(TEXT("no down shift"), FindCommentFrameShift(Nodes, Groups, Spacing).IsSet());
		   const TOptional<FCommentFrameSideShift> Side = FindCommentFrameSideShift(Nodes, { 0, 0, 0 }, Groups, Spacing);
		   TestFalse(
			   *FString::Printf(
				   TEXT("no side shift splits the overlapping comment (moved %d node(s))"),
				   Side.IsSet() ? Side->MovedNodes.Num() : 0
			   ),
			   Side.IsSet()
		   );
	   });
}

BEGIN_DEFINE_SPEC(
	FK2CommentMembershipSpec,
	"Project.Unit Tests.GraphFormatter.K2.CommentMembership",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
UEdGraph* Graph{ nullptr };

template<typename TNode>
TNode* Place(TNode* Node, const FVector2D Position) const
{
	Node->NodePosX = FMath::RoundToInt(Position.X);
	Node->NodePosY = FMath::RoundToInt(Position.Y);
	return Node;
}

UK2Node_CustomEvent* AddCustomEventNode(const TCHAR* Name, const FVector2D Position) const
{
	FGraphNodeCreator<UK2Node_CustomEvent> Creator(*Graph);
	UK2Node_CustomEvent* Node = Creator.CreateNode(false);
	Node->CustomFunctionName = Name;
	Creator.Finalize();
	return Place(Node, Position);
}

UK2Node_CallFunction* AddPrint(const FVector2D Position) const
{
	FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
	UK2Node_CallFunction* Node = Creator.CreateNode(false);
	Node->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("PrintString")));
	Creator.Finalize();
	return Place(Node, Position);
}

UEdGraphNode_Comment* AddComment(const FVector2D Position) const
{
	FGraphNodeCreator<UEdGraphNode_Comment> Creator(*Graph);
	UEdGraphNode_Comment* Node = Creator.CreateNode(false);
	Creator.Finalize();
	Node->NodeWidth = FMath::RoundToInt(CommentSize.X);
	Node->NodeHeight = FMath::RoundToInt(CommentSize.Y);
	return Place(Node, Position);
}

void Chain(UEdGraphNode& From, UEdGraphNode& To)
{
	UEdGraphPin* Output = From.FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
	UEdGraphPin* Input = To.FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
	TestTrue(
		TEXT("the execution pins link"),
		Output != nullptr && Input != nullptr && Graph->GetSchema()->TryCreateConnection(Output, Input)
	);
}

FK2FormatResult FormatScope(const TSet<UEdGraphNode*>& Scope) const
{
	const FGraphFormattingStyle::FScopedRuleOverride Override(
		FString::Printf(TEXT("CellSize = %d"), static_cast<int32>(Cell))
	);
	FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Graph);
	Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
	return FK2GraphFormatter::Format(*Graph, Geometry, Scope, EK2WireRouting::Keep);
}
END_DEFINE_SPEC(FK2CommentMembershipSpec)

void FK2CommentMembershipSpec::Define()
{
	BeforeEach(
		[this]()
		{
			const FString PackageName = FString::Printf(
				TEXT("/Temp/GraphFormatterCommentMembership/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
			);
			UPackage* Package = CreatePackage(*PackageName);
			Package->SetFlags(RF_Transient);
			UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(
				AActor::StaticClass(),
				Package,
				TEXT("BP_CommentMembership"),
				BPTYPE_Normal,
				UBlueprint::StaticClass(),
				UBlueprintGeneratedClass::StaticClass()
			);
			Blueprint->SetFlags(RF_Transient);
			Graph = Blueprint->UbergraphPages[0];
			for (UEdGraphNode* Existing : TArray<UEdGraphNode*>(Graph->Nodes))
			{
				Graph->RemoveNode(Existing);
			}
		}
	);

	It(TEXT("Given comments named out of creation order when listed then only the comments come back in stable key order"),
	   [this]()
	   {
		   UEdGraphNode_Comment* Third = AddComment(FVector2D(0.0, 0.0));
		   UEdGraphNode_Comment* First = AddComment(FVector2D(1024.0, 0.0));
		   AddCustomEventNode(TEXT("Between"), FVector2D(512.0, 512.0));
		   UEdGraphNode_Comment* Second = AddComment(FVector2D(0.0, 1024.0));
		   TestTrue(
			   TEXT("renamed the third"),
			   Third->Rename(TEXT("Comment_C"), nullptr, REN_DontCreateRedirectors | REN_NonTransactional)
		   );
		   TestTrue(
			   TEXT("renamed the first"),
			   First->Rename(TEXT("Comment_A"), nullptr, REN_DontCreateRedirectors | REN_NonTransactional)
		   );
		   TestTrue(
			   TEXT("renamed the second"),
			   Second->Rename(TEXT("Comment_B"), nullptr, REN_DontCreateRedirectors | REN_NonTransactional)
		   );
		   const TArray<const UEdGraphNode_Comment*> Expected = { First, Second, Third };
		   TestTrue(TEXT("comments sorted by stable key, event left out"), CommentsInStableOrder(*Graph) == Expected);
	   });

	It(TEXT("Given a selected node that a stale comment member list names but that sits outside the comment when formatted then no C1 names it"),
	   [this]()
	   {
		   UK2Node_CustomEvent* Start = AddCustomEventNode(TEXT("Start"), FVector2D(900.0, 700.0));
		   UK2Node_CallFunction* First = AddPrint(FVector2D(100.0, 300.0));
		   UK2Node_CallFunction* Stale = AddPrint(FVector2D(1500.0, -200.0));
		   Chain(*Start, *First);
		   Chain(*First, *Stale);
		   AddCustomEventNode(TEXT("Elsewhere"), FVector2D(-4000.0, 4000.0));
		   UEdGraphNode_Comment* Comment = AddComment(FVector2D(-4000.0, -4000.0));
		   Comment->AddNodeUnderComment(Stale);
		   const FK2FormatResult Result = FormatScope(TSet<UEdGraphNode*>{ Start, First, Stale });
		   TestTrue(TEXT("the layout is applied"), Result.Status == EK2FormatStatus::Formatted);
		   const FString Leaves = FString::Printf(TEXT("C1: selected '%s' leaves"), *Stale->GetName());
		   const bool bReported =
			   Result.Diagnostics.ContainsByPredicate([&Leaves](const FString& Line) { return Line.Contains(Leaves); });
		   TestFalse(*FString::Printf(TEXT("no C1 for '%s', which was never inside"), *Stale->GetName()), bReported);
	   });
}
} // namespace GraphFormatter::K2::CommentFrameTests

#endif
