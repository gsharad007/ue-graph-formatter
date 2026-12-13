"""Swap one plugin source file with a saved copy, or put the current one back.

Usage: swap_file.py old RELATIVE_PATH SAVED_COPY | restore RELATIVE_PATH
old: parks the current file in Saved/GraphFormatterHarness/parked/, copies SAVED_COPY in, touches it.
restore: puts the parked file back and touches it. Refuses when nothing is parked.
"""
import os
import pathlib
import shutil
import sys

PLUGIN = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter")
PARKED = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/parked")


def parked_path(relative):
    return PARKED / pathlib.Path(relative).name


def park(relative, saved):
    target = PLUGIN / relative
    parked = parked_path(relative)
    if parked.exists():
        sys.exit(f"{parked} already exists; restore first")
    PARKED.mkdir(parents=True, exist_ok=True)
    shutil.copy2(target, parked)
    shutil.copyfile(saved, target)
    os.utime(target)
    print("old file in place from", saved)


def restore(relative):
    target = PLUGIN / relative
    parked = parked_path(relative)
    if not parked.exists():
        sys.exit("nothing parked")
    shutil.copyfile(parked, target)
    parked.unlink()
    os.utime(target)
    print("current file restored")


if sys.argv[1] == "old":
    park(sys.argv[2], sys.argv[3])
elif sys.argv[1] == "restore":
    restore(sys.argv[2])
