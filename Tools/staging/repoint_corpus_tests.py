import pathlib
import sys

PATH = pathlib.Path(__file__).resolve().parents[2] / "Source/GraphFormatter/Private/Tests/K2BlueprintCorpusTests.cpp"
REPLACEMENTS = [
    (
        '"Project.Unit Tests.GraphFormatter.K2Corpus.MergeReroutes.HoveredActor"',
        '"Project.Unit Tests.GraphFormatter.K2Corpus.MergeReroutes.PauseMenuTest"',
    ),
    (
        'TEXT("/Game/Services/World/DS_HoveredActor.DS_HoveredActor")',
        'TEXT("/Game/Tests/UI/Test_PauseMenu.Test_PauseMenu")',
    ),
    (
        '"Project.Unit Tests.GraphFormatter.K2Corpus.RerouteStaysInComment.TheLight"',
        '"Project.Unit Tests.GraphFormatter.K2Corpus.RerouteStaysInComment.DomeExperienceCamera"',
    ),
    (
        'const TCHAR* ObjectPath = TEXT("/Game/Blueprints/CommandChair/BP_TheLight.BP_TheLight");\n'
        '\tUBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);\n'
        '\tif (Source == nullptr)\n'
        '\t{\n'
        '\t\tAddError(FString::Printf(TEXT("Could not load \'%s\'."), ObjectPath));\n'
        '\t\treturn false;\n'
        '\t}\n'
        '\tUEdGraph* SourceGraph = nullptr;',
        'const TCHAR* ObjectPath =\n'
        '\t\tTEXT("/Game/Development/LightGalleyDome_Tests/Blueprints/BPC_DomeExperienceCamera.BPC_DomeExperienceCamera");\n'
        '\tUBlueprint* Source = LoadObject<UBlueprint>(nullptr, ObjectPath);\n'
        '\tif (Source == nullptr)\n'
        '\t{\n'
        '\t\tAddError(FString::Printf(TEXT("Could not load \'%s\'."), ObjectPath));\n'
        '\t\treturn false;\n'
        '\t}\n'
        '\tUEdGraph* SourceGraph = nullptr;',
    ),
]

raw = PATH.read_bytes().decode("utf-8")
eol = "\r\n" if "\r\n" in raw else "\n"
text = raw.replace("\r\n", "\n")
for old, new in REPLACEMENTS:
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:70]!r}")
    text = text.replace(old, new)
PATH.write_bytes(text.replace("\n", eol).encode("utf-8"))
print("repointed")
