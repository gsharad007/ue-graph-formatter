"""Apply clang-format in place to the plugin's authored C++ files, or to the files named on the command line.

Usage: fmt.py [FILE ...]
Prints only the files whose bytes changed.
"""
import pathlib
import subprocess
import sys

CLANG_FORMAT = r"C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Tools\Llvm\x64\bin\clang-format.exe"
SOURCE = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")


def targets():
    if len(sys.argv) > 1:
        return [pathlib.Path(name) for name in sys.argv[1:]]
    return [p for p in sorted(SOURCE.rglob("*")) if p.suffix in (".h", ".cpp") and "ThirdParty" not in p.parts]


def main():
    for path in targets():
        before = path.read_bytes()
        subprocess.run([CLANG_FORMAT, "-i", "-style=file", "-fallback-style=none", str(path)], check=True)
        if path.read_bytes() != before:
            print("formatted", path.name)


main()
