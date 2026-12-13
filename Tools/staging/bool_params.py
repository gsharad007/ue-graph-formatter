"""List functions in the plugin's own C++ that take a bool parameter.

Usage: bool_params.py [--tests]
Prints file, line, function name and the bool parameters. Vendored code is excluded.
"""
import collections
import pathlib
import re
import sys

sys.path.insert(0, "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/_pydeps")
import lizard  # noqa: E402

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")
BOOL_PARAMETER = re.compile(r"\bbool\b\s*&?\s*(\w+)?")


def source_files(include_tests):
    for path in sorted(ROOT.rglob("*")):
        if path.suffix not in (".cpp", ".h") or "ThirdParty" in path.parts:
            continue
        if ("Tests" in path.parts) == include_tests:
            yield path


def main():
    include_tests = "--tests" in sys.argv
    by_name = collections.defaultdict(list)
    for path in source_files(include_tests):
        info = lizard.analyze_file(str(path))
        for function in info.function_list:
            bools = [p for p in function.full_parameters if BOOL_PARAMETER.search(p)]
            if bools:
                by_name[function.name].append((path.name, function.start_line, bools))
    for name, sites in sorted(by_name.items()):
        for file, line, bools in sites:
            print(f"{file}:{line} {name} {bools}")
    print(f"functions with bool parameters: {len(by_name)}")


main()
