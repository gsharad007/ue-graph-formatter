/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterToolbar.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Count.h"
#include "Animation/AnimBlueprint.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "FormatChoice.h"
#include "FormatterCommands.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBox.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "GraphFormattingStyle.h"
#include "HAL/FileManager.h"
#include "K2/K2GraphFormatter.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace GraphFormatter::Tests::Toolbar
{
enum class EBlockKind : uint8
{
	Clickable,
	Other,
};

enum class ECommandAvailability : uint8
{
	Available,
	Unavailable,
};

[[nodiscard]]
FString DescribeBlock(const FMultiBlock& Block)
{
	if (Block.GetType() == EMultiBlockType::ToolBarComboButton) { return TEXT("Options"); }
	if (const TSharedPtr<const FUICommandInfo> Command = Block.GetAction())
	{
		return Command->GetCommandName().ToString();
	}
	return Block.GetDirectActions().CanExecute() ? TEXT("Action") : TEXT("Disabled");
}

[[nodiscard]]
EBlockKind BlockKindOf(const FMultiBlock& Block)
{
	const EMultiBlockType Type = Block.GetType();
	const bool bClickable = Type == EMultiBlockType::ToolBarButton || Type == EMultiBlockType::ToolBarComboButton
						 || Type == EMultiBlockType::MenuEntry;
	return bClickable ? EBlockKind::Clickable : EBlockKind::Other;
}

[[nodiscard]]
FString DescribeBlocks(const FMultiBox& Box)
{
	TArray<FString> Names;
	for (const TSharedRef<const FMultiBlock>& Block : Box.GetBlocks())
	{
		if (BlockKindOf(*Block) == EBlockKind::Clickable) { Names.Add(DescribeBlock(*Block)); }
	}
	return FString::Join(Names, TEXT(", "));
}

[[nodiscard]]
FString ToolbarFor(const EToolbarScope Scope)
{
	FToolBarBuilder Builder(MakeShared<FUICommandList>(), FMultiBoxCustomization::None);
	FillFormatterToolbar(Builder, Scope);
	return DescribeBlocks(Builder.GetMultiBox().Get());
}

[[nodiscard]]
FString MenuFor(const EOptionsMenu Menu)
{
	FMenuBuilder Builder(true, MakeShared<FUICommandList>());
	FillOptionsMenu(Builder, Menu);
	return DescribeBlocks(Builder.GetMultiBox().Get());
}

[[nodiscard]]
FCanExecuteAction CanExecuteWhen(const ECommandAvailability Availability)
{
	return FCanExecuteAction::CreateLambda([Availability]() { return Availability == ECommandAvailability::Available; });
}

[[nodiscard]]
TSharedRef<FUICommandList> CommandListWith(const ECommandAvailability Format, const ECommandAvailability Tidy)
{
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	const TSharedRef<FUICommandList> CommandList = MakeShared<FUICommandList>();
	CommandList->MapAction(Commands.FormatGraph, FExecuteAction(), CanExecuteWhen(Format));
	CommandList->MapAction(Commands.TidyGraph, FExecuteAction(), CanExecuteWhen(Tidy));
	return CommandList;
}

[[nodiscard]]
FString DescribeArrows(const TSharedRef<FUICommandList>& CommandList)
{
	FToolBarBuilder Builder(CommandList, FMultiBoxCustomization::None);
	FillFormatterToolbar(Builder, EToolbarScope::BlueprintEditor);
	TArray<FString> States;
	for (const TSharedRef<const FMultiBlock>& Block : Builder.GetMultiBox()->GetBlocks())
	{
		if (Block->GetType() != EMultiBlockType::ToolBarComboButton) { continue; }
		States.Add(Block->GetDirectActions().CanExecute() ? TEXT("enabled") : TEXT("disabled"));
	}
	return FString::Join(States, TEXT(", "));
}

[[nodiscard]]
TSharedRef<FUICommandList> CommandListMapping(const TConstArrayView<TSharedPtr<FUICommandInfo>> Commands)
{
	const TSharedRef<FUICommandList> CommandList = MakeShared<FUICommandList>();
	for (const TSharedPtr<FUICommandInfo>& Command : Commands)
	{
		CommandList->MapAction(Command, FExecuteAction());
	}
	return CommandList;
}

[[nodiscard]]
int32 CountMapped(const FUICommandList& CommandList, const TConstArrayView<TSharedPtr<FUICommandInfo>> Commands)
{
	return static_cast<int32>(Algo::CountIf(
		Commands,
		[&CommandList](const TSharedPtr<FUICommandInfo>& Command) { return CommandList.IsActionMapped(Command); }
	));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterToolbarBlueprintTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.BlueprintEditorShowsFormatTidyFlatSpline",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterToolbarBlueprintTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestEqual(
		TEXT("Format and Tidy each have an options arrow; Flat Spline follows"),
		ToolbarFor(EToolbarScope::BlueprintEditor),
		FString(TEXT("FormatGraph, Options, TidyGraph, Options, StraightenConnections"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterToolbarOtherEditorTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.OtherGraphEditorsShowFormatOnly",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterToolbarOtherEditorTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestEqual(
		TEXT("Tidy, reroute options, Compare and Flat Spline need a Blueprint graph"),
		ToolbarFor(EToolbarScope::OtherGraphEditor),
		FString(TEXT("FormatGraph"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterToolbarMenusTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.OptionsOfferRerouteChoicesDisabledLocalVariablesAndCompare",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterToolbarMenusTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestEqual(
		TEXT("Format options end with Compare"),
		MenuFor(EOptionsMenu::Format),
		FString(TEXT("FormatGraphWithRouting, FormatGraphKeepWires, Disabled, CompareFormatters"))
	);
	TestEqual(
		TEXT("Tidy options"), MenuFor(EOptionsMenu::Tidy), FString(TEXT("TidyGraphWithRouting, TidyGraphKeepWires, Disabled"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterToolbarArrowsTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.OptionsArrowsFollowTheirCommand",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterToolbarArrowsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr ECommandAvailability Yes = ECommandAvailability::Available;
	constexpr ECommandAvailability No = ECommandAvailability::Unavailable;
	TestEqual(
		TEXT("Format disabled, Tidy enabled"), DescribeArrows(CommandListWith(No, Yes)), FString(TEXT("disabled, enabled"))
	);
	TestEqual(
		TEXT("Format enabled, Tidy disabled"), DescribeArrows(CommandListWith(Yes, No)), FString(TEXT("enabled, disabled"))
	);
	TestEqual(TEXT("both enabled"), DescribeArrows(CommandListWith(Yes, Yes)), FString(TEXT("enabled, enabled")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterToolbarScopeTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.ScopeFollowsTheEditedAsset",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterToolbarScopeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UObject* Blueprint = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transient);
	UObject* AnimBlueprint = NewObject<UAnimBlueprint>(GetTransientPackage(), NAME_None, RF_Transient);
	UObject* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	constexpr EToolbarScope BlueprintScope = EToolbarScope::BlueprintEditor;
	constexpr EToolbarScope OtherScope = EToolbarScope::OtherGraphEditor;
	TestTrue(TEXT("a Blueprint"), ToolbarScopeOf(TArray<UObject*>{ Blueprint }) == BlueprintScope);
	TestTrue(TEXT("an Animation Blueprint"), ToolbarScopeOf(TArray<UObject*>{ AnimBlueprint }) == BlueprintScope);
	TestTrue(TEXT("a Material"), ToolbarScopeOf(TArray<UObject*>{ Material }) == OtherScope);
	TestTrue(
		TEXT("a Blueprint after other objects"), ToolbarScopeOf(TArray<UObject*>{ nullptr, Material, Blueprint }) == BlueprintScope
	);
	TestTrue(TEXT("no object"), ToolbarScopeOf(TArray<UObject*>{}) == OtherScope);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCommandListsUnmapTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.UnmapRemovesTheCommandsFromEveryTrackedList",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FCommandListsUnmapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	const TArray<TSharedPtr<FUICommandInfo>> Mapped{ Commands.FormatGraph,
													 Commands.TidyGraph,
													 Commands.StraightenConnections };
	const TSharedRef<FUICommandList> First = CommandListMapping(Mapped);
	const TSharedRef<FUICommandList> Second = CommandListMapping(Mapped);
	FMappedCommandLists Lists;
	Lists.Track(First);
	Lists.Track(Second);
	Lists.Track(First);
	TestEqual(TEXT("each list is tracked once"), Lists.NumTracked(), 2);
	TestEqual(TEXT("the commands are mapped"), CountMapped(*First, Mapped), Mapped.Num());
	Lists.UnmapAll(Mapped);
	TestEqual(TEXT("the first list maps none of them"), CountMapped(*First, Mapped), 0);
	TestEqual(TEXT("the second list maps none of them"), CountMapped(*Second, Mapped), 0);
	TestEqual(TEXT("no list stays tracked"), Lists.NumTracked(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCommandListsDropTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.ClosedEditorCommandListsAreDropped",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FCommandListsDropTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FMappedCommandLists Lists;
	TSharedPtr<FUICommandList> Closed = MakeShared<FUICommandList>();
	Lists.Track(Closed.ToSharedRef());
	Closed.Reset();
	const TSharedRef<FUICommandList> Open = MakeShared<FUICommandList>();
	Lists.Track(Open);
	TestEqual(TEXT("a closed editor's list is dropped when the next list is tracked"), Lists.NumTracked(), 1);
	return true;
}

struct FChoiceCase
{
	const TCHAR* Name = nullptr;
	FFormatChoice Choice{};
	EChoiceAvailability OnOtherGraph = EChoiceAvailability::Available;
};

constexpr FChoiceCase ChoiceCases[] = {
	{ TEXT("Format"),					  { EFormatLayout::FollowStyle, EFormatWires::FollowStyle }, EChoiceAvailability::Available   },
	{ TEXT("Format + Route Wires"),        { EFormatLayout::FollowStyle, EFormatWires::Route },       EChoiceAvailability::Unavailable },
	{ TEXT("Format Without New Reroutes"), { EFormatLayout::FollowStyle, EFormatWires::Keep },        EChoiceAvailability::Unavailable },
	{ TEXT("Tidy"),						{ EFormatLayout::Tidy, EFormatWires::FollowStyle },        EChoiceAvailability::Unavailable },
	{ TEXT("Tidy + Route Wires"),          { EFormatLayout::Tidy, EFormatWires::Route },              EChoiceAvailability::Unavailable },
	{ TEXT("Tidy Without New Reroutes"),   { EFormatLayout::Tidy, EFormatWires::Keep },               EChoiceAvailability::Unavailable },
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatChoiceOtherGraphTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.TidyAndWireOptionsNeedABlueprintGraph",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatChoiceOtherGraphTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestTrue(TEXT("a Blueprint graph"), GraphFamilyOf(GetDefault<UEdGraphSchema_K2>()) == EGraphFamily::Blueprint);
	TestTrue(TEXT("a Material graph"), GraphFamilyOf(GetDefault<UMaterialGraphSchema>()) == EGraphFamily::Other);
	TestTrue(TEXT("no schema"), GraphFamilyOf(nullptr) == EGraphFamily::Other);
	for (const FChoiceCase& Case : ChoiceCases)
	{
		const EChoiceAvailability OnBlueprint = ChoiceAvailability(Case.Choice, EGraphFamily::Blueprint);
		TestTrue(*FString::Printf(TEXT("%s on a Blueprint graph"), Case.Name), OnBlueprint == EChoiceAvailability::Available);
		const EChoiceAvailability OnOther = ChoiceAvailability(Case.Choice, EGraphFamily::Other);
		TestTrue(*FString::Printf(TEXT("%s on another graph"), Case.Name), OnOther == Case.OnOtherGraph);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatChoiceWireRoutingTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.WireChoiceOverridesTheStyleOnlyWhenExplicit",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatChoiceWireRoutingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using K2::EK2WireRouting;
	FGraphFormattingStyle Routes;
	Routes.bRouteWiresOnFormat = true;
	FGraphFormattingStyle Keeps;
	Keeps.bRouteWiresOnFormat = false;
	TestTrue(TEXT("follow a routing style"), ResolveWireRouting(EFormatWires::FollowStyle, Routes) == EK2WireRouting::Route);
	TestTrue(TEXT("follow a keeping style"), ResolveWireRouting(EFormatWires::FollowStyle, Keeps) == EK2WireRouting::Keep);
	TestTrue(TEXT("route over a keeping style"), ResolveWireRouting(EFormatWires::Route, Keeps) == EK2WireRouting::Route);
	TestTrue(TEXT("keep over a routing style"), ResolveWireRouting(EFormatWires::Keep, Routes) == EK2WireRouting::Keep);
	return true;
}

constexpr int32 FixtureCellSize = 96;

[[nodiscard]]
FString MakeStyleFolder()
{
	const FString Folder = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(
			FPaths::AutomationTransientDir(), TEXT("GraphFormatterToolbar"), FGuid::NewGuid().ToString(EGuidFormats::Digits)
		)
	);
	IFileManager::Get().MakeDirectory(*Folder, true);
	return Folder;
}

[[nodiscard]]
FString FixtureStyle()
{
	return FString::Printf(
		TEXT("Version = 1\nLayoutMode = CanonicalReflow\nRouteWiresOnFormat = true\nCellSize = %d\n"), FixtureCellSize
	);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatChoiceTidyLayoutTest,
	"Project.Unit Tests.GraphFormatter.Toolbar.TidyKeepsAuthoredPlacesAndTheOtherFileRules",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatChoiceTidyLayoutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestFalse(TEXT("Format adds no layout rule"), LayoutRuleOverride(EFormatLayout::FollowStyle).IsSet());
	const TOptional<FString> TidyRules = LayoutRuleOverride(EFormatLayout::Tidy);
	if (!TestTrue(TEXT("Tidy adds a layout rule"), TidyRules.IsSet())) { return false; }
	const FString Folder = MakeStyleFolder();
	TestTrue(
		TEXT("wrote the fixture style"),
		FFileHelper::SaveStringToFile(FixtureStyle(), *FPaths::Combine(Folder, TEXT(".graph-format")))
	);
	const FGraphFormattingStyle Defaults;
	const FGraphFormattingStyle Fixture = FGraphFormattingStyle::LoadForDirectory(Folder, Folder);
	TestTrue(TEXT("the fixture reflows"), Fixture.LayoutMode == EGraphFormatterK2LayoutMode::FullReflow);
	TestNotEqual(
		TEXT("the fixture routing rule is not the default"), Fixture.bRouteWiresOnFormat, Defaults.bRouteWiresOnFormat
	);
	TestNotEqual(TEXT("the fixture cell size is not the default"), Fixture.CellSize, Defaults.CellSize);
	const FGraphFormattingStyle::FScopedRuleOverride Override(TidyRules.GetValue());
	const FGraphFormattingStyle Tidied = FGraphFormattingStyle::LoadForDirectory(Folder, Folder);
	IFileManager::Get().DeleteDirectory(*Folder, false, true);
	TestTrue(TEXT("the Tidy style is valid"), Tidied.bIsValid);
	TestTrue(TEXT("Tidy keeps authored places"), Tidied.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout);
	TestTrue(TEXT("Tidy keeps the file's routing rule"), Tidied.bRouteWiresOnFormat);
	TestEqual(TEXT("Tidy keeps the file's cell size"), Tidied.CellSize, FixtureCellSize);
	return true;
}
} // namespace GraphFormatter::Tests::Toolbar

#endif
