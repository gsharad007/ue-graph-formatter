/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2CommentFrames.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

namespace GraphFormatter::K2::CommentFrameTests
{
namespace
{
constexpr double Padding = 64.0;
constexpr double Grid = 16.0;
constexpr double Cell = 128.0;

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
		   // Upper comment: a node and a reroute under it. Lower comment: one node 108 units below the reroute.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(100.0, 180.0, 142.0, 204.0),
										  Box(0.0, 312.0, 200.0, 412.0) };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 }
		   };
		   const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(Nodes, Groups, Padding, Grid, Cell);
		   if (!TestTrue(TEXT("a shift is found"), Shift.IsSet())) { return; }
		   TestEqual(TEXT("the line is the lower box's top"), Shift->Line, 240.0);
		   TestEqual(TEXT("one cell"), Shift->Delta, Cell);
		   TArray<FBox2D> Moved = Nodes;
		   Moved[2] = Moved[2].ShiftBy(FVector2D(0.0, Shift->Delta));
		   TestFalse(
			   TEXT("after the shift the boxes are apart"),
			   FindCommentFrameShift(Moved, Groups, Padding, Grid, Cell).IsSet()
		   );
	   });

	It(TEXT("Given member boxes apart but snapped boxes overlapping when checked then a shift is found"),
	   [this]()
	   {
		   // Unsnapped boxes end at 972 and start at 975; snapped they are 976 and 960.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 908.0), Box(0.0, 1039.0, 200.0, 1100.0) };
		   TestTrue(TEXT("a shift is found"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Padding, Grid, Cell).IsSet());
	   });

	It(TEXT("Given boxes that only touch when checked then a shift is found"),
	   [this]()
	   {
		   // Boxes end at 128 and start at 128.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0), Box(0.0, 192.0, 192.0, 256.0) };
		   TestTrue(TEXT("a shift is found"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Padding, Grid, Cell).IsSet());
	   });

	It(TEXT("Given boxes one grid step apart when checked then nothing moves"),
	   [this]()
	   {
		   // Boxes end at 128 and start at 144.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 192.0, 64.0), Box(0.0, 208.0, 192.0, 272.0) };
		   TestFalse(TEXT("no shift"), FindCommentFrameShift(Nodes, { { 0 }, { 1 } }, Padding, Grid, Cell).IsSet());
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
				   Padding,
				   Grid,
				   Cell
			   )
				   .IsSet()
		   );
	   });

	It(TEXT("Given comments whose members interleave vertically when checked then nothing moves"),
	   [this]()
	   {
		   // The upper comment has a member at the lower comment's height, so no horizontal line separates them.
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
				   Padding,
				   Grid,
				   Cell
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
		   const TOptional<FCommentFrameShift> Shift =
			   FindCommentFrameShift(Nodes, { { 2 }, { 1 }, { 0 } }, Padding, Grid, Cell);
		   if (!TestTrue(TEXT("a shift is found"), Shift.IsSet())) { return; }
		   TestEqual(TEXT("the line is the middle box's top"), Shift->Line, 128.0);
	   });

	It(TEXT("Given two member slices with a non-member between them when split then the comment becomes two slices"),
	   [this]()
	   {
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(0.0, 600.0, 200.0, 700.0),
										  Box(0.0, 300.0, 200.0, 400.0) };
		   const TArray<TArray<int32>> Slices =
			   SplitCommentSlices(Nodes, { true, true, true }, { 0, 1 }, Padding, Grid, 2.0 * Cell);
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
			   SplitCommentSlices(Nodes, { true, true, false }, { 0, 1 }, Padding, Grid, 2.0 * Cell).Num(),
			   1
		   );
	   });

	It(TEXT("Given a reroute stretching a comment into the next comment on the same row then the right comment and the nodes after it move right one cell"),
	   [this]()
	   {
		   // Left comment: a node and a reroute after it (box ends at 416). Right comment starts at 336. Node 3 follows.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(300.0, 40.0, 342.0, 64.0),
										  Box(400.0, 0.0, 600.0, 100.0),
										  Box(800.0, 0.0, 1000.0, 100.0) };
		   const TArray<int32> Bands = { 0, 0, 0, 0 };
		   const TArray<TArray<int32>> Groups = {
			   { 0, 1 },
               { 2 }
		   };
		   TestFalse(TEXT("no down shift"), FindCommentFrameShift(Nodes, Groups, Padding, Grid, Cell).IsSet());
		   const TOptional<FCommentFrameSideShift> Side =
			   FindCommentFrameSideShift(Nodes, Bands, Groups, Padding, Grid, Cell);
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
			   TEXT("after the shift the boxes are apart"),
			   FindCommentFrameSideShift(Moved, Bands, Groups, Padding, Grid, Cell).IsSet()
		   );
	   });

	It(TEXT("Given a left comment member right of the cut when shifted sideways then that member stays"),
	   [this]()
	   {
		   // Node 1 belongs to the left comment and sits below the right comment, right of its left edge.
		   const TArray<FBox2D> Nodes = { Box(0.0, 0.0, 200.0, 100.0),
										  Box(450.0, 200.0, 500.0, 300.0),
										  Box(400.0, 0.0, 600.0, 100.0) };
		   const TOptional<FCommentFrameSideShift> Side = FindCommentFrameSideShift(
			   Nodes,
			   {
				   0, 0, 0
           },
			   { { 0, 1 }, { 2 } },
			   Padding,
			   Grid,
			   Cell
		   );
		   if (!TestTrue(TEXT("a side shift is found"), Side.IsSet())) { return; }
		   TestEqual(TEXT("two cells clear the left box at 576"), Side->Delta, 2.0 * Cell);
		   TestTrue(TEXT("only the right comment moves"), Side->MovedNodes == TArray<int32>{ 2 });
	   });

	It(TEXT("Given a moved node that would land on a node outside the rows when checked then nothing moves"),
	   [this]()
	   {
		   // Node 3 reaches into the rows and moves; node 4 is below the rows, stays, and is in node 3's way.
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
				   Padding,
				   Grid,
				   Cell
			   )
				   .IsSet()
		   );
	   });

	It(TEXT("Given a third comment with members on both sides of the cut when checked then nothing moves"),
	   [this]()
	   {
		   // The third comment holds node 3 (in the rows, would move) and node 4 (below the rows, would stay).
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
		   TestFalse(
			   TEXT("no side shift"),
			   FindCommentFrameSideShift(Nodes, { 0, 0, 0, 0, 1 }, Groups, Padding, Grid, Cell).IsSet()
		   );
	   });

	It(TEXT("Given a third comment lower in the same graph piece across the cut when shifted sideways then only the rows of the two boxes move"),
	   [this]()
	   {
		   // Nodes 3 and 4 are one comment in the same layout component, below both boxes, on both sides of the cut.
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
			   FindCommentFrameSideShift(Nodes, { 0, 0, 0, 0, 0 }, Groups, Padding, Grid, Cell);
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
		   TestTrue(
			   TEXT("a side shift is found"),
			   FindCommentFrameSideShift(Nodes, { 0, 0, 0 }, Groups, Padding, Grid, Cell).IsSet()
		   );
	   });
}
} // namespace GraphFormatter::K2::CommentFrameTests

#endif
