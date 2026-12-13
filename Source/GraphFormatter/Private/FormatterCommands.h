/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/Commands.h"
#include "Styling/ISlateStyle.h"
#include "FormatterStyle.h"

class FFormatterCommands : public TCommands<FFormatterCommands>
{
public:
	FFormatterCommands()
		: TCommands<FFormatterCommands>(
			  "GraphFormatterEditor",
			  NSLOCTEXT("Contexts", "GraphFormatterEditor", "Graph Formatter Editor"),
			  NAME_None,
			  FFormatterStyle::Get()->GetStyleSetName()
		  )
	{
	}

	TSharedPtr<FUICommandInfo> FormatGraph;
	TSharedPtr<FUICommandInfo> FormatGraphWithRouting;
	TSharedPtr<FUICommandInfo> FormatGraphKeepWires;
	TSharedPtr<FUICommandInfo> TidyGraph;
	TSharedPtr<FUICommandInfo> TidyGraphWithRouting;
	TSharedPtr<FUICommandInfo> TidyGraphKeepWires;

	TSharedPtr<FUICommandInfo> CompareFormatters;
	TSharedPtr<FUICommandInfo> StraightenConnections;
	TSharedPtr<FUICommandInfo> PlaceBlock;
	virtual void RegisterCommands() override;
};
