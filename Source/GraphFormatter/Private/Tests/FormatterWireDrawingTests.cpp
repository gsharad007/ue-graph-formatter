/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterWireDrawing.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CoreGlobals.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "GraphEditorSettings.h"
#include "HAL/FileManager.h"
#include "MaterialGraph/MaterialGraphSchema.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"

namespace GraphFormatter::Tests::WireDrawing
{
struct FWireDrawingCase
{
	const TCHAR* What = nullptr;
	EWireDrawingScope Scope = EWireDrawingScope::NotServed;
	EGraphWireDrawing Style = EGraphWireDrawing::Editor;
	EWireDrawingSession Session = EWireDrawingSession::FollowStyle;
	EGraphWireDrawing Expected = EGraphWireDrawing::Editor;
};

constexpr EWireDrawingScope Served = EWireDrawingScope::Served;
constexpr EWireDrawingScope NotServed = EWireDrawingScope::NotServed;
constexpr EGraphWireDrawing EditorWires = EGraphWireDrawing::Editor;
constexpr EGraphWireDrawing StraightWires = EGraphWireDrawing::Straight;
constexpr EWireDrawingSession FollowStyle = EWireDrawingSession::FollowStyle;
constexpr EWireDrawingSession Inverted = EWireDrawingSession::Inverted;

constexpr FWireDrawingCase WireDrawingCases[] = {
	{ TEXT("the file asks for the editor's wires"),      Served,    EditorWires,   FollowStyle, EditorWires   },
	{ TEXT("the file asks for straight wires"),          Served,    StraightWires, FollowStyle, StraightWires },
	{ TEXT("the toggle straightens the editor's wires"), Served,    EditorWires,   Inverted,    StraightWires },
	{ TEXT("the toggle restores the editor's wires"),    Served,    StraightWires, Inverted,    EditorWires   },
	{ TEXT("an unserved graph ignores the file"),        NotServed, StraightWires, FollowStyle, EditorWires   },
	{ TEXT("an unserved graph ignores the toggle"),      NotServed, EditorWires,   Inverted,    EditorWires   },
};

constexpr TCHAR SavedTangentSection[] = TEXT("GraphFormatter.StraightenConnections");
constexpr TCHAR MountRoot[] = TEXT("/GraphFormatterWireDrawingTest/");

[[nodiscard]]
const TCHAR* DrawingName(const EGraphWireDrawing Drawing)
{ return Drawing == EGraphWireDrawing::Straight ? TEXT("Straight") : TEXT("Editor"); }

[[nodiscard]]
FString DescribeDrawing(const FFormatterWireDrawing& Drawing, const UEdGraph& Graph)
{ return DrawingName(Drawing.DrawingFor(Graph)); }

[[nodiscard]]
FString WireDrawingStyle(const TCHAR* Drawing)
{ return FString::Printf(TEXT("Version = 1\nInheritParentConfig = false\nWireDrawing = %s\n"), Drawing); }

class FMountedStyleFolder
{
public:
	FMountedStyleFolder()
		: Suffix(FGuid::NewGuid().ToString(EGuidFormats::Digits))
		, Root(
			  FPaths::ConvertRelativePathToFull(
				  FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("GraphFormatterWireDrawing"), Suffix)
			  )
		  )
	{
		IFileManager::Get().MakeDirectory(*Root, true);
		FPackageName::RegisterMountPoint(MountRoot, Root + TEXT("/"));
	}

	~FMountedStyleFolder()
	{
		FPackageName::UnRegisterMountPoint(MountRoot, Root + TEXT("/"));
		IFileManager::Get().DeleteDirectory(*Root, false, true);
	}

	FMountedStyleFolder(const FMountedStyleFolder&) = delete;
	FMountedStyleFolder(FMountedStyleFolder&&) = delete;
	FMountedStyleFolder& operator=(const FMountedStyleFolder&) = delete;
	FMountedStyleFolder& operator=(FMountedStyleFolder&&) = delete;

	[[nodiscard]]
	UPackage& MakePackage() const
	{
		UPackage* Package = CreatePackage(*(FString(MountRoot) + TEXT("P_") + Suffix));
		Package->SetFlags(RF_Transient);
		return *Package;
	}

	[[nodiscard]]
	FString StyleFile() const
	{ return FPaths::Combine(Root, TEXT(".graph-format")); }

private:
	FString Suffix;
	FString Root;
};

[[nodiscard]]
UEdGraph* MakeGraph(UPackage& Package, UClass& Schema)
{
	UEdGraph* Graph = NewObject<UEdGraph>(&Package, NAME_None, RF_Transient);
	Graph->Schema = &Schema;
	return Graph;
}

[[nodiscard]]
FString DescribeTangents(const UGraphEditorSettings& Settings)
{
	const TArray<FString> Tangents{
		Settings.ForwardSplineTangentFromHorizontalDelta.ToString(),
		Settings.ForwardSplineTangentFromVerticalDelta.ToString(),
		Settings.BackwardSplineTangentFromHorizontalDelta.ToString(),
		Settings.BackwardSplineTangentFromVerticalDelta.ToString(),
	};
	return FString::Join(Tangents, TEXT(" "));
}

[[nodiscard]]
FString DescribeSavedTangents()
{
	TArray<FString> Lines;
	if (!GConfig->GetSection(SavedTangentSection, Lines, GEditorPerProjectIni)) { return TEXT("no section"); }
	return FString::Join(Lines, TEXT("\n"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FWireDrawingScopeTest,
	"Project.Unit Tests.GraphFormatter.WireDrawing.ServesOnlyPlainBlueprintSchemas",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FWireDrawingScopeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestTrue(TEXT("a Blueprint graph"), WireDrawingScopeOf(UEdGraphSchema_K2::StaticClass()) == Served);
	TestTrue(TEXT("a Material graph"), WireDrawingScopeOf(UMaterialGraphSchema::StaticClass()) == NotServed);
	TestTrue(TEXT("a graph without a schema"), WireDrawingScopeOf(nullptr) == NotServed);
	const UClass* AnimationSchema =
		FindObject<UClass>(FTopLevelAssetPath(TEXT("/Script/AnimGraph"), TEXT("AnimationGraphSchema")));
	if (!TestNotNull(TEXT("the Animation graph schema is loaded"), AnimationSchema)) { return false; }
	TestTrue(TEXT("the Animation graph schema is a Blueprint schema"), AnimationSchema->IsChildOf<UEdGraphSchema_K2>());
	TestTrue(TEXT("an Animation graph keeps its own drawing"), WireDrawingScopeOf(AnimationSchema) == NotServed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FWireDrawingDecisionTest,
	"Project.Unit Tests.GraphFormatter.WireDrawing.SessionToggleInvertsTheFileValue",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FWireDrawingDecisionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	for (const FWireDrawingCase& Case : WireDrawingCases)
	{
		TestEqual(
			Case.What,
			FString(DrawingName(ResolveWireDrawing(Case.Scope, Case.Style, Case.Session))),
			FString(DrawingName(Case.Expected))
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FWireDrawingStyleCacheTest,
	"Project.Unit Tests.GraphFormatter.WireDrawing.StyleIsReadOnceUntilForgotten",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FWireDrawingStyleCacheTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FMountedStyleFolder Folder;
	UPackage& Package = Folder.MakePackage();
	const UEdGraph* Blueprint = MakeGraph(Package, *UEdGraphSchema_K2::StaticClass());
	const UEdGraph* Material = MakeGraph(Package, *UMaterialGraphSchema::StaticClass());
	const TSharedRef<FFormatterWireDrawing> Drawing = MakeShared<FFormatterWireDrawing>();
	TestTrue(
		TEXT("wrote a straight style"),
		FFileHelper::SaveStringToFile(WireDrawingStyle(TEXT("Straight")), *Folder.StyleFile())
	);
	TestEqual(
		TEXT("the folder file straightens Blueprint wires"), DescribeDrawing(*Drawing, *Blueprint), FString(TEXT("Straight"))
	);
	TestEqual(
		TEXT("a Material graph keeps the editor's wires"), DescribeDrawing(*Drawing, *Material), FString(TEXT("Editor"))
	);
	TestTrue(
		TEXT("wrote an editor style"), FFileHelper::SaveStringToFile(WireDrawingStyle(TEXT("Editor")), *Folder.StyleFile())
	);
	TestEqual(TEXT("painting reuses the cached value"), DescribeDrawing(*Drawing, *Blueprint), FString(TEXT("Straight")));
	Drawing->ForgetStyles();
	TestEqual(TEXT("forgetting reads the file again"), DescribeDrawing(*Drawing, *Blueprint), FString(TEXT("Editor")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FWireDrawingNoSettingsTest,
	"Project.Unit Tests.GraphFormatter.WireDrawing.SessionToggleSavesNoEditorSettings",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FWireDrawingNoSettingsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const UGraphEditorSettings& Settings = *GetDefault<UGraphEditorSettings>();
	const FString TangentsBefore = DescribeTangents(Settings);
	const FString SavedBefore = DescribeSavedTangents();
	const UEdGraph* Graph = MakeGraph(*GetTransientPackage(), *UEdGraphSchema_K2::StaticClass());
	const TSharedRef<FFormatterWireDrawing> Drawing = MakeShared<FFormatterWireDrawing>();

	const FString FromFile = DescribeDrawing(*Drawing, *Graph);
	Drawing->ToggleSession();
	const FString Toggled = DescribeDrawing(*Drawing, *Graph);
	Drawing->ToggleSession();
	TestNotEqual(TEXT("the toggle inverts the file's drawing"), Toggled, FromFile);
	TestEqual(TEXT("a second toggle follows the file again"), DescribeDrawing(*Drawing, *Graph), FromFile);
	TestEqual(TEXT("Unreal's per-user wire curves are untouched"), DescribeTangents(Settings), TangentsBefore);
	TestEqual(TEXT("nothing is written to the per-user editor config"), DescribeSavedTangents(), SavedBefore);
	return true;
}
} // namespace GraphFormatter::Tests::WireDrawing

#endif
