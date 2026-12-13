"""Print the size of the large known folders and files on C:.

Usage: disk_report.py
"""
import os
import pathlib

HOME = pathlib.Path.home()
TARGETS = [
    pathlib.Path("C:/pagefile.sys"),
    pathlib.Path("C:/hiberfil.sys"),
    pathlib.Path("C:/ProgramData/Epic/UnrealBuildAccelerator"),
    HOME / "AppData/Local/Temp",
    HOME / "AppData/Local/UnrealEngine",
    HOME / "AppData/Local/Zed",
    HOME / "AppData/Local/CrashDumps",
    HOME / ".cache",
    HOME / ".cargo",
    HOME / ".rustup",
    HOME / "AppData/Local/Microsoft/VisualStudio",
]


def size_of(path):
    if path.is_file():
        return path.stat().st_size
    total = 0
    for root, _, files in os.walk(path, onerror=lambda error: None):
        for name in files:
            try:
                total += os.lstat(os.path.join(root, name)).st_size
            except OSError:
                pass
    return total


for target in TARGETS:
    try:
        exists = target.exists()
    except OSError:
        exists = False
    if not exists:
        print(f"{'missing':>10}  {target}")
        continue
    try:
        print(f"{size_of(target) / 2**30:8.2f} GB  {target}")
    except OSError as error:
        print(f"{'error':>10}  {target} {error}")
