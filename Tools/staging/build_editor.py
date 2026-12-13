"""Run the same UBT command as the build-editor-dev task, writing the full log to build_editor.log here.

Usage: build_editor.py
Prints the last lines and any error lines, and exits with the UBT exit code.
"""
import pathlib
import subprocess
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1")
LOG = pathlib.Path(__file__).resolve().parent / "build_editor.log"
COMMAND = [
    str(ROOT / "Engine/Build/BatchFiles/Build.bat"),
    "LabradorEditor",
    "Win64",
    "Development",
    str(ROOT / "Labrador/Labrador.uproject"),
    "-NoHotReloadFromIDE",
    "-StaticAnalyzer=None",
]

with LOG.open("w", encoding="utf-8", errors="replace") as log:
    completed = subprocess.run(COMMAND, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, text=True)
lines = LOG.read_text(encoding="utf-8", errors="replace").splitlines()
errors = [line for line in lines if ": error" in line or "fatal error" in line]
for line in errors[:40]:
    print(line)
print("\n".join(lines[-12:]))
print("exit", completed.returncode)
sys.exit(completed.returncode)
