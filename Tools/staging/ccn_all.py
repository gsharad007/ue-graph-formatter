import pathlib
import sys

sys.path.insert(0, "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/_pydeps")
import lizard  # noqa: E402

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")
LIMIT = int(sys.argv[1]) if len(sys.argv) > 1 else 15
for path in sorted(ROOT.rglob("*")):
    if path.suffix not in (".cpp", ".h") or "ThirdParty" in path.parts or "Tests" in path.parts:
        continue
    for function in lizard.analyze_file(str(path)).function_list:
        if function.cyclomatic_complexity > LIMIT:
            print("%4d %4d %6d %s (%s)" % (function.cyclomatic_complexity, function.nloc, function.start_line, function.name, path.name))
