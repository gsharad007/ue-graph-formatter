/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphCommandTarget.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "Engine/Blueprint.h"
#include "Formatter.h"
#include "MaterialEditor/PreviewMaterial.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"

namespace GraphFormatter::Tests
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphCommandTargetTest,
	"Project.Unit Tests.GraphFormatter.CommandTarget.ToolbarPicksOnlyAnUnambiguousGraph",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphCommandTargetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr EGraphFocus No = EGraphFocus::Unfocused;
	constexpr EGraphFocus Yes = EGraphFocus::Focused;
	TestEqual(TEXT("no visible graph: no target"), ChooseGraphCommandTarget({}), INDEX_NONE);
	TestEqual(TEXT("one visible graph without focus: that graph"), ChooseGraphCommandTarget({ No }), 0);
	TestEqual(TEXT("two graphs of one asset, the second focused: the second"), ChooseGraphCommandTarget({ No, Yes }), 1);
	TestEqual(TEXT("two graphs of one asset, neither focused: no target"), ChooseGraphCommandTarget({ No, No }), INDEX_NONE);
	TestEqual(TEXT("two focused graphs: no target"), ChooseGraphCommandTarget({ Yes, Yes }), INDEX_NONE);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphCommandMaterialCopyTest,
	"Project.Unit Tests.GraphFormatter.CommandTarget.MaterialEditorCopyIsSupported",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphCommandMaterialCopyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const UMaterial* Material = NewObject<UMaterial>(GetTransientPackage());
	const UPreviewMaterial* Copy = NewObject<UPreviewMaterial>(GetTransientPackage());
	TestTrue(TEXT("a material asset is supported"), FFormatter::IsAssetSupported(Material));
	TestTrue(TEXT("the Material editor's preview copy is supported"), FFormatter::IsAssetSupported(Copy));
	TestFalse(TEXT("a package is not supported"), FFormatter::IsAssetSupported(GetTransientPackage()));
	return true;
}

[[nodiscard]]
FString DescribeOwner(const TOptional<FGraphOwner>& Owner)
{
	if (!Owner.IsSet() || Owner->Object == nullptr) { return TEXT("no owner"); }
	const TCHAR* Source = Owner->Source == EGraphOwnerSource::ToolbarObject ? TEXT("toolbar object") : TEXT("Outer chain");
	return FString::Printf(TEXT("%s from the %s"), *Owner->Object->GetName(), Source);
}

[[nodiscard]]
FString OwnerName(const UObject& Object, const TCHAR* Source)
{ return FString::Printf(TEXT("%s from the %s"), *Object.GetName(), Source); }

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphCommandOwnerToolbarTest,
	"Project.Unit Tests.GraphFormatter.CommandTarget.ToolbarObjectOwnsTheGraphsInsideIt",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphCommandOwnerToolbarTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UBlueprint* Blueprint = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transient);
	UEdGraph* Graph = NewObject<UEdGraph>(Blueprint, NAME_None, RF_Transient);
	const UEdGraph* Nested = NewObject<UEdGraph>(Graph, NAME_None, RF_Transient);
	const TArray<TWeakObjectPtr<UObject>> Toolbar{ Blueprint };
	const FString Expected = OwnerName(*Blueprint, TEXT("toolbar object"));
	TestEqual(TEXT("a Blueprint graph"), DescribeOwner(ResolveGraphOwner(*Graph, Toolbar)), Expected);
	TestEqual(TEXT("a graph nested in a Blueprint graph"), DescribeOwner(ResolveGraphOwner(*Nested, Toolbar)), Expected);
	const UEdGraph* Loose = NewObject<UEdGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	TestEqual(
		TEXT("a graph outside every asset"), DescribeOwner(ResolveGraphOwner(*Loose, Toolbar)), FString(TEXT("no owner"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphCommandOwnerPreviewCopyTest,
	"Project.Unit Tests.GraphFormatter.CommandTarget.OwnerFollowsTheGraphIntoANewPreviewCopy",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphCommandOwnerPreviewCopyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UMaterial* Asset = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UPreviewMaterial* OldCopy = NewObject<UPreviewMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UPreviewMaterial* NewCopy = NewObject<UPreviewMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UEdGraph* Graph = NewObject<UEdGraph>(OldCopy, NAME_None, RF_Transient);
	const TArray<TWeakObjectPtr<UObject>> Toolbar{ Asset, OldCopy };
	TestEqual(
		TEXT("before the refresh the toolbar's copy owns the graph"),
		DescribeOwner(ResolveGraphOwner(*Graph, Toolbar)),
		OwnerName(*OldCopy, TEXT("toolbar object"))
	);
	TestTrue(
		TEXT("the graph moves into the new copy"),
		Graph->Rename(nullptr, NewCopy, REN_DontCreateRedirectors | REN_DoNotDirty | REN_NonTransactional)
	);
	TestEqual(
		TEXT("after the Material editor moves the graph into a new copy, that copy owns it"),
		DescribeOwner(ResolveGraphOwner(*Graph, Toolbar)),
		OwnerName(*NewCopy, TEXT("Outer chain"))
	);
	UBlueprint* Blueprint = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transient);
	const UEdGraph* Nested =
		NewObject<UEdGraph>(NewObject<UEdGraph>(Blueprint, NAME_None, RF_Transient), NAME_None, RF_Transient);
	TestEqual(
		TEXT("without a toolbar object the outermost supported asset owns the graph"),
		DescribeOwner(ResolveGraphOwner(*Nested, {})),
		OwnerName(*Blueprint, TEXT("Outer chain"))
	);
	return true;
}
} // namespace GraphFormatter::Tests

#endif
