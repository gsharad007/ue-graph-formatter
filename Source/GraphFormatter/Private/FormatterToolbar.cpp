/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterToolbar.h"

#include "Algo/AnyOf.h"
#include "Engine/Blueprint.h"
#include "FormatterCommands.h"
#include "FormatterStyle.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/SToolBarButtonBlock.h"
#include "Framework/MultiBox/SToolBarComboButtonBlock.h"
#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "GraphFormatter"

namespace GraphFormatter
{
namespace ToolbarPrivate
{
struct FOptionsEntries
{
	TSharedPtr<FUICommandInfo> Primary;
	TSharedPtr<FUICommandInfo> RouteWires;
	TSharedPtr<FUICommandInfo> KeepWires;
	TSharedPtr<FUICommandInfo> Compare;
	FText LocalVariablesLabel;
	FText ArrowToolTip;
};

[[nodiscard]]
FSlateIcon FormatterIcon(const FName Name)
{ return FSlateIcon(FFormatterStyle::Get()->GetStyleSetName(), Name); }

[[nodiscard]]
FSlateIcon EditorIcon(const FName Name)
{ return FSlateIcon(FAppStyle::GetAppStyleSetName(), Name); }

[[nodiscard]]
bool IsNeverAvailable()
{ return false; }

[[nodiscard]]
FOptionsEntries EntriesFor(const EOptionsMenu Menu)
{
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	if (Menu == EOptionsMenu::Tidy)
	{
		return { Commands.TidyGraph,
				 Commands.TidyGraphWithRouting,
				 Commands.TidyGraphKeepWires,
				 nullptr,
				 LOCTEXT("TidyLocalVariables", "Tidy + Local Variables"),
				 LOCTEXT("TidyOptions", "Tidy options") };
	}
	return { Commands.FormatGraph,
			 Commands.FormatGraphWithRouting,
			 Commands.FormatGraphKeepWires,
			 Commands.CompareFormatters,
			 LOCTEXT("FormatLocalVariables", "Format + Local Variables"),
			 LOCTEXT("FormatOptions", "Format options") };
}

[[nodiscard]]
TSharedRef<SWidget> MakeOptionsMenu(const TWeakPtr<const FUICommandList> CommandList, const EOptionsMenu Menu)
{
	FMenuBuilder Builder(true, CommandList.Pin());
	FillOptionsMenu(Builder, Menu);
	return Builder.MakeWidget();
}

[[nodiscard]]
bool CanExecutePrimary(const TWeakPtr<const FUICommandList> CommandList, const TSharedPtr<FUICommandInfo> Primary)
{
	const TSharedPtr<const FUICommandList> Pinned = CommandList.Pin();
	return Pinned.IsValid() && Primary.IsValid() && Pinned->CanExecuteAction(Primary.ToSharedRef());
}

void AddIconButton(FToolBarBuilder& Builder, const TSharedPtr<FUICommandInfo>& Command, const FSlateIcon& Icon, const FName HighlightName)
{
	const TSharedPtr<FToolBarButtonBlock> Block =
		Builder.AddToolBarButton(Command, NAME_None, TAttribute<FText>(), TAttribute<FText>(), Icon, HighlightName);
	if (Block.IsValid()) { Block->SetLabelVisibility(EVisibility::Collapsed); }
}

void AddOptionsArrow(FToolBarBuilder& Builder, const EOptionsMenu Menu)
{
	const FOptionsEntries Entries = EntriesFor(Menu);
	const TWeakPtr<const FUICommandList> CommandList(Builder.GetTopCommandList());
	const FUIAction ArrowAction(
		FExecuteAction(), FCanExecuteAction::CreateStatic(&CanExecutePrimary, CommandList, Entries.Primary)
	);
	const TSharedPtr<FToolBarComboButtonBlock> Block = Builder.AddComboButton(
		ArrowAction,
		FOnGetContent::CreateStatic(&MakeOptionsMenu, CommandList, Menu),
		Entries.ArrowToolTip,
		Entries.ArrowToolTip,
		FSlateIcon(),
		true
	);
	if (Block.IsValid()) { Block->SetLabelVisibility(EVisibility::Collapsed); }
}
} // namespace ToolbarPrivate

void FMappedCommandLists::Track(const TSharedRef<FUICommandList>& CommandList)
{
	const auto IsClosed = [](const TWeakPtr<FUICommandList>& Tracked) { return !Tracked.IsValid(); };
	CommandLists.RemoveAll(IsClosed);
	CommandLists.AddUnique(TWeakPtr<FUICommandList>(CommandList));
}

void FMappedCommandLists::UnmapAll(const TConstArrayView<TSharedPtr<FUICommandInfo>> Commands)
{
	for (const TWeakPtr<FUICommandList>& WeakCommandList : CommandLists)
	{
		const TSharedPtr<FUICommandList> CommandList = WeakCommandList.Pin();
		if (!CommandList.IsValid()) { continue; }
		for (const TSharedPtr<FUICommandInfo>& Command : Commands)
		{
			CommandList->UnmapAction(Command);
		}
	}
	CommandLists.Reset();
}

int32 FMappedCommandLists::NumTracked() const { return CommandLists.Num(); }

EToolbarScope ToolbarScopeOf(const TConstArrayView<UObject*> EditedObjects)
{
	const bool bEditsBlueprint =
		Algo::AnyOf(EditedObjects, [](const UObject* Object) { return Object != nullptr && Object->IsA<UBlueprint>(); });
	return bEditsBlueprint ? EToolbarScope::BlueprintEditor : EToolbarScope::OtherGraphEditor;
}

void FillFormatterToolbar(FToolBarBuilder& Builder, const EToolbarScope Scope)
{
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	Builder.BeginSection("GraphFormatter");
	ToolbarPrivate::AddIconButton(
		Builder, Commands.FormatGraph, ToolbarPrivate::FormatterIcon("GraphFormatter.ApplyIcon"), "GraphFormatter"
	);
	if (Scope == EToolbarScope::BlueprintEditor)
	{
		ToolbarPrivate::AddOptionsArrow(Builder, EOptionsMenu::Format);
		ToolbarPrivate::AddIconButton(
			Builder, Commands.TidyGraph, ToolbarPrivate::EditorIcon("GraphEditor.Clean"), "GraphFormatterTidy"
		);
		ToolbarPrivate::AddOptionsArrow(Builder, EOptionsMenu::Tidy);
		ToolbarPrivate::AddIconButton(
			Builder, Commands.StraightenConnections, ToolbarPrivate::FormatterIcon("GraphFormatter.StraightenIcon"), "GraphFormatterStraighten"
		);
	}
	Builder.EndSection();
}

void FillOptionsMenu(FMenuBuilder& Builder, const EOptionsMenu Menu)
{
	const ToolbarPrivate::FOptionsEntries Entries = ToolbarPrivate::EntriesFor(Menu);
	Builder.AddMenuEntry(
		Entries.RouteWires, NAME_None, TAttribute<FText>(), TAttribute<FText>(), ToolbarPrivate::EditorIcon("GraphEditor.PinIcon")
	);
	Builder.AddMenuEntry(Entries.KeepWires);
	Builder.AddMenuEntry(
		Entries.LocalVariablesLabel,
		LOCTEXT(
			"LocalVariablesNotImplemented", "Not implemented yet: would read long data wires through local variables instead of drawing them across the graph."
		),
		ToolbarPrivate::EditorIcon("Graph.Function.FunctionLocalVariableIcon"),
		FUIAction(FExecuteAction(), FCanExecuteAction::CreateStatic(&ToolbarPrivate::IsNeverAvailable))
	);
	if (!Entries.Compare.IsValid()) { return; }
	Builder.AddSeparator();
	Builder.AddMenuEntry(
		Entries.Compare, NAME_None, TAttribute<FText>(), TAttribute<FText>(), ToolbarPrivate::EditorIcon("BlueprintDif.HorizontalDiff")
	);
}
} // namespace GraphFormatter

#undef LOCTEXT_NAMESPACE
