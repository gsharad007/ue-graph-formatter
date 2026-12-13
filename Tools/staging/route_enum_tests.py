"""Replace the bool wire-routing argument of the K2 format calls in the tests with EK2WireRouting.

Usage: route_enum_tests.py
"""
import pathlib
import re

TESTS = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source/GraphFormatter/Private/Tests")
ROUTING = {"true": "EK2WireRouting::Route", "false": "EK2WireRouting::Keep"}
DIRECT_CALL = re.compile(r"(FK2GraphFormatter::Format\([^;]*?,\s*)(true|false)(\s*\))")
FIXTURE_CALL = re.compile(r"(\b(?:Fixture|Probe|On\.Fixture|Off\.Fixture)\.Format\([^;]*?,\s*)(true|false)(\s*[,)])")


def rewrite(text):
    text = DIRECT_CALL.sub(lambda m: m.group(1) + ROUTING[m.group(2)] + m.group(3), text)
    return FIXTURE_CALL.sub(lambda m: m.group(1) + ROUTING[m.group(2)] + m.group(3), text)


def main():
    for path in sorted(TESTS.glob("*.cpp")):
        data = path.read_bytes()
        text = data.decode("utf-8")
        new_text = rewrite(text)
        if new_text != text:
            path.write_bytes(new_text.encode("utf-8"))
            print("rewrote", path.name, sum(1 for a, b in zip(text.split("\n"), new_text.split("\n")) if a != b))


main()
