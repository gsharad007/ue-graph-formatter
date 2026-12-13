/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterCommands.h"

#define LOCTEXT_NAMESPACE "GraphFormatter"

void FFormatterCommands::RegisterCommands()
{
	UI_COMMAND(
		FormatGraph,
		"Format Graph",
		"Format: lay out this graph (or the selected nodes) with the folder's .graph-format rules. The arrow next "
		"to it has the reroute options.",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		FormatGraphWithRouting,
		"Format + Route Wires",
		"Format, then add reroute nodes where wires still cross, pass under nodes, run backward or are very long",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		FormatGraphKeepWires,
		"Format Without New Reroutes",
		"Format, but add no reroute nodes and keep your reroute nodes, even when the .graph-format file sets "
		"RouteWiresOnFormat",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		TidyGraph,
		"Tidy Graph",
		"Tidy: keep each event group where you put it and repair overlaps and wires (PreserveHumanLayout for "
		"this press). The arrow next to it has the reroute options.",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		TidyGraphWithRouting,
		"Tidy + Route Wires",
		"Tidy, then add reroute nodes where wires still cross, pass under nodes, run backward or are very long",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		TidyGraphKeepWires,
		"Tidy Without New Reroutes",
		"Tidy, but add no reroute nodes, even when the .graph-format file sets RouteWiresOnFormat",
		EUserInterfaceActionType::Button,
		FInputChord()
	);

	UI_COMMAND(
		CompareFormatters,
		"Compare A/B/C/D",
		"Open a blinded, source-preserving comparison between GraphFormatter, Blueprint Auto Layout, "
		"Adaptagrams/libavoid, and ELK Layered",
		EUserInterfaceActionType::Button,
		FInputChord()
	);
	UI_COMMAND(
		StraightenConnections,
		"Flat Spline Rendering",
		"Draw Blueprint wires the other way from the folder's .graph-format WireDrawing value, for this editor session "
		"only. Nothing is saved, no node moves and no wire is routed",
		EUserInterfaceActionType::ToggleButton,
		FInputChord()
	);
	UI_COMMAND(
		PlaceBlock,
		"Place block",
		"Place selected nodes to appropriate position",
		EUserInterfaceActionType::Button,
		FInputChord(EKeys::E, true, false, false, false)
	);
}

#undef LOCTEXT_NAMESPACE
