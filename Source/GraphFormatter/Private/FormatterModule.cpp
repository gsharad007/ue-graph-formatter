/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "CoreMinimal.h"

#include "Algo/AnyOf.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphUtilities.h"
#include "Editor.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "GraphEditor.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "SGraphPanel.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/Docking/SDockTab.h"

#include "Benchmark/GraphFormatterBenchmark.h"
#include "FormatChoice.h"
#include "Formatter.h"
#include "FormatterCommands.h"
#include "FormatterLog.h"
#include "FormatterStyle.h"
#include "FormatterToolbar.h"
#include "FormatterWireDrawing.h"
#include "GraphCommandTarget.h"

#define LOCTEXT_NAMESPACE "GraphFormatter"

namespace
{
using GraphFormatter::FFormatterWireDrawing;

struct FFormatterCommandContext
{
	TArray<TWeakObjectPtr<UObject>> Objects{};
};

struct FResolvedGraphTarget
{
	SGraphEditor* Editor = nullptr;
	UObject* Object = nullptr;
};

enum class EFormattingSupport : uint8
{
	Supported,
	Unsupported,
};

enum class EGraphEditability : uint8
{
	Editable,
	ReadOnly,
};

enum class EToolbarExtension : uint8
{
	Extend,
	Skip,
};

enum class EContextMatch : uint8
{
	Matches,
	Foreign,
};

[[nodiscard]]
IAssetEditorInstance* EditorInstanceOf(UObject* Object)
{
	UAssetEditorSubsystem* AssetEditors = GEditor != nullptr ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()
															 : nullptr;
	return AssetEditors != nullptr && Object != nullptr ? AssetEditors->FindEditorForAsset(Object, false) : nullptr;
}

[[nodiscard]]
EContextMatch MatchContext(const GraphFormatter::FGraphOwner& Owner, const FFormatterCommandContext& Context)
{
	if (Owner.Source == GraphFormatter::EGraphOwnerSource::ToolbarObject) { return EContextMatch::Matches; }
	const IAssetEditorInstance* OwnerEditor = EditorInstanceOf(Owner.Object);
	const auto SharesOwnerEditor = [OwnerEditor](const TWeakObjectPtr<UObject>& Object)
	{ return EditorInstanceOf(Object.Get()) == OwnerEditor; };
	const bool bSameEditor = OwnerEditor != nullptr && Algo::AnyOf(Context.Objects, SharesOwnerEditor);
	return bSameEditor ? EContextMatch::Matches : EContextMatch::Foreign;
}

[[nodiscard]]
UObject* FindContextObjectForEditor(const SGraphEditor* Editor, const FFormatterCommandContext& Context)
{
	const UEdGraph* Graph = Editor != nullptr ? Editor->GetCurrentGraph() : nullptr;
	if (Graph == nullptr) { return nullptr; }
	const TOptional<GraphFormatter::FGraphOwner> Owner = GraphFormatter::ResolveGraphOwner(*Graph, Context.Objects);
	if (!Owner.IsSet() || MatchContext(*Owner, Context) == EContextMatch::Foreign) { return nullptr; }
	return Owner->Object;
}

void CollectGraphEditors(const TSharedRef<SWidget>& Widget, TArray<SGraphEditor*>& OutEditors)
{
	if (!Widget->GetVisibility().IsVisible()) { return; }
	if (Widget->GetType() == TEXT("SGraphEditor"))
	{
		OutEditors.Add(StaticCast<SGraphEditor*>(&Widget.Get()));
		return;
	}

	FChildren* Children = Widget->GetChildren();
	if (Children == nullptr) { return; }
	for (int32 Index = 0; Index < Children->Num(); ++Index)
	{
		CollectGraphEditors(Children->GetChildAt(Index), OutEditors);
	}
}

[[nodiscard]]
TArray<IAssetEditorInstance*> EditorInstancesOf(const FFormatterCommandContext& Context)
{
	TArray<IAssetEditorInstance*> Instances;
	for (const TWeakObjectPtr<UObject>& WeakObject : Context.Objects)
	{
		if (IAssetEditorInstance* Instance = EditorInstanceOf(WeakObject.Get())) { Instances.AddUnique(Instance); }
	}
	return Instances;
}

[[nodiscard]]
TArray<SGraphEditor*> GraphEditorsOf(IAssetEditorInstance& Instance)
{
	TArray<SGraphEditor*> Editors;
	const TSharedPtr<FTabManager> TabManager = Instance.GetAssociatedTabManager();
	const TSharedPtr<SDockTab> EditorRootTab = TabManager.IsValid() ? TabManager->GetOwnerTab() : nullptr;
	if (EditorRootTab.IsValid()) { CollectGraphEditors(EditorRootTab->GetContent(), Editors); }
	return Editors;
}

void AddTarget(SGraphEditor* Editor, const FFormatterCommandContext& Context, TArray<FResolvedGraphTarget>& Targets)
{
	UObject* Object = FindContextObjectForEditor(Editor, Context);
	if (Object == nullptr) { return; }
	const bool bKnown =
		Targets.ContainsByPredicate([Editor](const FResolvedGraphTarget& Target) { return Target.Editor == Editor; });
	if (!bKnown) { Targets.Add({ Editor, Object }); }
}

void CollectActiveGraphTargets(const FFormatterCommandContext& Context, TArray<FResolvedGraphTarget>& OutTargets)
{
	for (IAssetEditorInstance* Instance : EditorInstancesOf(Context))
	{
		for (SGraphEditor* Editor : GraphEditorsOf(*Instance))
		{
			AddTarget(Editor, Context, OutTargets);
		}
	}
}

TOptional<FResolvedGraphTarget> GraphTargetUnderCursor(const FFormatterCommandContext& Context)
{
	SGraphEditor* CursorEditor = FFormatter::FindGraphEditorByCursor();
	UObject* Object = FindContextObjectForEditor(CursorEditor, Context);
	if (Object == nullptr) { return {}; }
	return FResolvedGraphTarget{ CursorEditor, Object };
}

TArray<GraphFormatter::EGraphFocus> FocusOf(const TConstArrayView<FResolvedGraphTarget> Candidates)
{
	TArray<GraphFormatter::EGraphFocus> Focus;
	for (const FResolvedGraphTarget& Candidate : Candidates)
	{
		Focus.Add(
			Candidate.Editor->HasAnyUserFocusOrFocusedDescendants() ? GraphFormatter::EGraphFocus::Focused
																	: GraphFormatter::EGraphFocus::Unfocused
		);
	}
	return Focus;
}

TOptional<FResolvedGraphTarget> ResolveGraphTarget(const TSharedPtr<const FFormatterCommandContext>& Context)
{
	if (!Context.IsValid()) { return {}; }
	if (TOptional<FResolvedGraphTarget> CursorTarget = GraphTargetUnderCursor(*Context)) { return CursorTarget; }
	TArray<FResolvedGraphTarget> Candidates;
	CollectActiveGraphTargets(*Context, Candidates);
	AddTarget(FFormatter::FindGraphEditorForTopLevelWindow(), *Context, Candidates);
	const int32 Chosen = GraphFormatter::ChooseGraphCommandTarget(FocusOf(Candidates));
	if (Chosen == INDEX_NONE) { return {}; }
	return Candidates[Chosen];
}

[[nodiscard]]
EFormattingSupport FormattingSupportOf(const UObject* Object)
{ return FFormatter::IsAssetSupported(Object) ? EFormattingSupport::Supported : EFormattingSupport::Unsupported; }

[[nodiscard]]
EGraphEditability EditabilityOf(const SGraphEditor* Editor)
{
	const SGraphPanel* Panel = Editor != nullptr ? Editor->GetGraphPanel() : nullptr;
	return Panel != nullptr && Panel->IsGraphEditable() ? EGraphEditability::Editable : EGraphEditability::ReadOnly;
}

[[nodiscard]]
TOptional<FResolvedGraphTarget> ResolveFormattableTarget(const TSharedPtr<const FFormatterCommandContext>& Context)
{
	const TOptional<FResolvedGraphTarget> Target = ResolveGraphTarget(Context);
	if (!Target.IsSet() || FormattingSupportOf(Target->Object) == EFormattingSupport::Unsupported) { return {}; }
	if (EditabilityOf(Target->Editor) == EGraphEditability::ReadOnly) { return {}; }
	return Target;
}

[[nodiscard]]
const UEdGraph* FormattableGraph(const TSharedPtr<const FFormatterCommandContext>& Context)
{
	const TOptional<FResolvedGraphTarget> Target = ResolveFormattableTarget(Context);
	return Target.IsSet() ? Target->Editor->GetCurrentGraph() : nullptr;
}

bool CanExecuteGraphCommand(const TSharedPtr<const FFormatterCommandContext> Context)
{ return ResolveFormattableTarget(Context).IsSet(); }

bool CanExecuteFormatChoice(const TSharedPtr<const FFormatterCommandContext> Context, const GraphFormatter::FFormatChoice Choice)
{
	using GraphFormatter::EChoiceAvailability;
	const UEdGraph* Graph = FormattableGraph(Context);
	return Graph != nullptr
		&& GraphFormatter::ChoiceAvailability(Choice, GraphFormatter::GraphFamilyOf(Graph->GetSchema()))
			   == EChoiceAvailability::Available;
}

bool CanExecuteK2GraphCommand(const TSharedPtr<const FFormatterCommandContext> Context)
{
	const UEdGraph* Graph = FormattableGraph(Context);
	return Graph != nullptr && GraphFormatter::GraphFamilyOf(Graph->GetSchema()) == GraphFormatter::EGraphFamily::Blueprint;
}

void PrepareGraphCommand(UObject* Object, SGraphEditor* Editor)
{ FFormatter::Instance().SetCurrentEditor(Editor, Object); }

void ExecuteFormatGraph(
	const TSharedPtr<const FFormatterCommandContext> Context,
	const GraphFormatter::FFormatChoice Choice,
	const TWeakPtr<FFormatterWireDrawing> WireDrawing
)
{
	if (const TSharedPtr<FFormatterWireDrawing> Drawing = WireDrawing.Pin()) { Drawing->ForgetStyles(); }
	const TOptional<FResolvedGraphTarget> Target = ResolveGraphTarget(Context);
	if (!Target.IsSet() || FormattingSupportOf(Target->Object) == EFormattingSupport::Unsupported) { return; }

	PrepareGraphCommand(Target->Object, Target->Editor);
	FFormatter::Instance().Format(Choice);
}

void ExecutePlaceBlock(const TSharedPtr<const FFormatterCommandContext> Context)
{
	const TOptional<FResolvedGraphTarget> Target = ResolveGraphTarget(Context);
	if (!Target.IsSet() || FormattingSupportOf(Target->Object) == EFormattingSupport::Unsupported) { return; }

	PrepareGraphCommand(Target->Object, Target->Editor);
	FFormatter::Instance().PlaceBlock();
}

void ExecuteCompareFormatters(const TSharedPtr<const FFormatterCommandContext> Context)
{
	const TOptional<FResolvedGraphTarget> Target = ResolveGraphTarget(Context);
	if (!Target.IsSet() || Target->Editor == nullptr || Target->Object == nullptr) { return; }

	const TValueOrError<void, FString> Opened =
		GraphFormatter::Benchmark::FGraphFormatterBenchmark::Open(*Target->Editor, *Target->Object);
	if (Opened.HasError())
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Could not start formatter comparison: %s"), *Opened.GetError());
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Opened.GetError()));
	}
}

void ToggleWireDrawing(const TSharedPtr<const FFormatterCommandContext> Context, const TWeakPtr<FFormatterWireDrawing> WireDrawing)
{
	const TSharedPtr<FFormatterWireDrawing> Drawing = WireDrawing.Pin();
	if (!Drawing.IsValid()) { return; }
	Drawing->ForgetStyles();
	Drawing->ToggleSession();
	const TOptional<FResolvedGraphTarget> Target = ResolveGraphTarget(Context);
	SGraphPanel* Panel = Target.IsSet() ? Target->Editor->GetGraphPanel() : nullptr;
	if (Panel != nullptr) { Panel->Invalidate(EInvalidateWidgetReason::Paint); }
}

bool IsStraightWireDrawingChecked(
	const TSharedPtr<const FFormatterCommandContext> Context, const TWeakPtr<FFormatterWireDrawing> WireDrawing
)
{
	const TSharedPtr<FFormatterWireDrawing> Drawing = WireDrawing.Pin();
	const TOptional<FResolvedGraphTarget> Target = Drawing.IsValid() ? ResolveGraphTarget(Context)
																	 : TOptional<FResolvedGraphTarget>();
	const UEdGraph* Graph = Target.IsSet() ? Target->Editor->GetCurrentGraph() : nullptr;
	return Graph != nullptr && Drawing->DrawingFor(*Graph) == GraphFormatter::EGraphWireDrawing::Straight;
}

[[nodiscard]]
EToolbarExtension ToolbarExtensionFor(const TConstArrayView<UObject*> Objects)
{
	const bool bAnySupported =
		Algo::AnyOf(Objects, [](const UObject* Object) { return FFormatter::IsAssetSupported(Object); });
	return bAnySupported ? EToolbarExtension::Extend : EToolbarExtension::Skip;
}

[[nodiscard]]
TSharedRef<FFormatterCommandContext> MakeContext(const TConstArrayView<UObject*> Objects)
{
	TSharedRef<FFormatterCommandContext> Context = MakeShared<FFormatterCommandContext>();
	for (UObject* Object : Objects)
	{
		if (Object != nullptr) { Context->Objects.Add(Object); }
	}
	return Context;
}

struct FFormatCommandBinding
{
	TSharedPtr<FUICommandInfo> Command;
	GraphFormatter::FFormatChoice Choice;
};

[[nodiscard]]
TArray<FFormatCommandBinding> FormatCommandBindings()
{
	using GraphFormatter::EFormatLayout;
	using GraphFormatter::EFormatWires;
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	return {
		{ Commands.FormatGraph,            { EFormatLayout::FollowStyle, EFormatWires::FollowStyle } },
		{ Commands.FormatGraphWithRouting, { EFormatLayout::FollowStyle, EFormatWires::Route }       },
		{ Commands.FormatGraphKeepWires,   { EFormatLayout::FollowStyle, EFormatWires::Keep }        },
		{ Commands.TidyGraph,              { EFormatLayout::Tidy, EFormatWires::FollowStyle }        },
		{ Commands.TidyGraphWithRouting,   { EFormatLayout::Tidy, EFormatWires::Route }              },
		{ Commands.TidyGraphKeepWires,     { EFormatLayout::Tidy, EFormatWires::Keep }               },
	};
}

[[nodiscard]]
TArray<TSharedPtr<FUICommandInfo>> MappedFormatterCommands()
{
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	return {
		Commands.FormatGraph,           Commands.FormatGraphWithRouting,
		Commands.FormatGraphKeepWires,  Commands.TidyGraph,
		Commands.TidyGraphWithRouting,  Commands.TidyGraphKeepWires,
		Commands.CompareFormatters,     Commands.PlaceBlock,
		Commands.StraightenConnections,
	};
}

void MapToolCommands(
	FUICommandList& CommandList,
	const TSharedPtr<const FFormatterCommandContext>& Context,
	const TWeakPtr<FFormatterWireDrawing>& WireDrawing
)
{
	const FFormatterCommands& Commands = FFormatterCommands::Get();
	CommandList.MapAction(
		Commands.CompareFormatters,
		FExecuteAction::CreateStatic(&ExecuteCompareFormatters, Context),
		FCanExecuteAction::CreateStatic(&CanExecuteK2GraphCommand, Context)
	);
	CommandList.MapAction(
		Commands.PlaceBlock,
		FExecuteAction::CreateStatic(&ExecutePlaceBlock, Context),
		FCanExecuteAction::CreateStatic(&CanExecuteGraphCommand, Context)
	);
	CommandList.MapAction(
		Commands.StraightenConnections,
		FExecuteAction::CreateStatic(&ToggleWireDrawing, Context, WireDrawing),
		FCanExecuteAction(),
		FIsActionChecked::CreateStatic(&IsStraightWireDrawingChecked, Context, WireDrawing)
	);
}

void MapCommands(
	FUICommandList& CommandList,
	const TSharedPtr<const FFormatterCommandContext>& Context,
	const TWeakPtr<FFormatterWireDrawing>& WireDrawing
)
{
	for (const FFormatCommandBinding& Binding : FormatCommandBindings())
	{
		CommandList.MapAction(
			Binding.Command,
			FExecuteAction::CreateStatic(&ExecuteFormatGraph, Context, Binding.Choice, WireDrawing),
			FCanExecuteAction::CreateStatic(&CanExecuteFormatChoice, Context, Binding.Choice)
		);
	}
	MapToolCommands(CommandList, Context, WireDrawing);
}
} // namespace

class FFormatterModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	[[nodiscard]]
	TSharedRef<FExtender> CreateToolbarExtender(TSharedRef<FUICommandList> CommandList, TArray<UObject*> Objects);
	void RemoveToolbarExtender();
	void UnmapCommands();
	void UnregisterWireDrawing();

	FDelegateHandle ToolbarExtenderDelegateHandle;
	GraphFormatter::FMappedCommandLists MappedCommandLists;
	TSharedPtr<GraphFormatter::FFormatterWireDrawing> WireDrawing;
};

IMPLEMENT_MODULE(FFormatterModule, GraphFormatter)

void FFormatterModule::StartupModule()
{
	FFormatterStyle::Initialize();
	FFormatterCommands::Register();
	WireDrawing = MakeShared<GraphFormatter::FFormatterWireDrawing>();
	FEdGraphUtilities::RegisterVisualPinConnectionFactory(WireDrawing);

	FAssetEditorExtender ToolbarDelegate = FAssetEditorExtender::CreateRaw(this, &FFormatterModule::CreateToolbarExtender);
	ToolbarExtenderDelegateHandle = ToolbarDelegate.GetHandle();
	FAssetEditorToolkit::GetSharedToolBarExtensibilityManager()->GetExtenderDelegates().Add(MoveTemp(ToolbarDelegate));
}

void FFormatterModule::ShutdownModule()
{
	FFormatter::Instance().CancelPendingFormat();
	RemoveToolbarExtender();
	UnmapCommands();
	UnregisterWireDrawing();
	FFormatterCommands::Unregister();
	FFormatterStyle::Shutdown();
}

TSharedRef<FExtender> FFormatterModule::CreateToolbarExtender(
	const TSharedRef<FUICommandList> CommandList, const TArray<UObject*> Objects
)
{
	TSharedRef<FExtender> Extender = MakeShared<FExtender>();
	if (ToolbarExtensionFor(Objects) == EToolbarExtension::Skip) { return Extender; }

	if (WireDrawing.IsValid()) { WireDrawing->ForgetStyles(); }
	MapCommands(*CommandList, MakeContext(Objects), TWeakPtr<GraphFormatter::FFormatterWireDrawing>(WireDrawing));
	MappedCommandLists.Track(CommandList);
	Extender->AddToolBarExtension(
		"Asset",
		EExtensionHook::After,
		CommandList,
		FToolBarExtensionDelegate::CreateStatic(&GraphFormatter::FillFormatterToolbar, GraphFormatter::ToolbarScopeOf(Objects))
	);
	return Extender;
}

void FFormatterModule::RemoveToolbarExtender()
{
	if (!ToolbarExtenderDelegateHandle.IsValid()) { return; }
	TArray<FAssetEditorExtender>& Delegates =
		FAssetEditorToolkit::GetSharedToolBarExtensibilityManager()->GetExtenderDelegates();
	Delegates.RemoveAll([this](const FAssetEditorExtender& Delegate)
						{ return Delegate.GetHandle() == ToolbarExtenderDelegateHandle; });
	ToolbarExtenderDelegateHandle.Reset();
}

void FFormatterModule::UnmapCommands()
{
	const TArray<TSharedPtr<FUICommandInfo>> Commands =
		FFormatterCommands::IsRegistered() ? MappedFormatterCommands() : TArray<TSharedPtr<FUICommandInfo>>();
	MappedCommandLists.UnmapAll(Commands);
}

void FFormatterModule::UnregisterWireDrawing()
{
	if (!WireDrawing.IsValid()) { return; }
	FEdGraphUtilities::UnregisterVisualPinConnectionFactory(WireDrawing);
	WireDrawing.Reset();
}

#undef LOCTEXT_NAMESPACE
