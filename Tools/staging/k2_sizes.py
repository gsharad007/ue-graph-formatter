import pathlib
import sys

sys.path.insert(0, "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/_pydeps")
import lizard  # noqa: E402

K2 = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source/GraphFormatter/Private/K2")
LIMIT = int(sys.argv[1]) if len(sys.argv) > 1 else 40
rows = []
for name in sys.argv[2:] or ["K2GraphFormatter.cpp", "K2LayoutCore.cpp", "K2RerouteRouter.cpp", "K2CommentFrames.cpp"]:
    info = lizard.analyze_file(str(K2 / name))
    for function in info.function_list:
        if function.nloc > LIMIT or function.cyclomatic_complexity > 15:
            rows.append((function.nloc, function.cyclomatic_complexity, function.start_line, function.name.split("::")[-1], name))
for row in sorted(rows, reverse=True):
    print("%5d %4d %6d %s (%s)" % row)
print("count", len(rows))
