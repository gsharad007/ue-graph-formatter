"""Swap the plugin Source folder with a backup, or put the current one back.

Usage: swap_source.py old BACKUP_DIR | restore
old: moves Source to Saved/GraphFormatterHarness/source_current and copies BACKUP_DIR in as Source.
restore: deletes the copied Source and moves source_current back. Refuses to run if the parked folder is missing.
"""
import pathlib
import shutil
import sys

PLUGIN = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter")
SOURCE = PLUGIN / "Source"
PARKED = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/source_current")


def park(backup):
    if PARKED.exists():
        sys.exit("source_current already exists; restore first")
    SOURCE.rename(PARKED)
    shutil.copytree(backup, SOURCE)
    print("old source in place from", backup)


def restore():
    if not PARKED.exists():
        sys.exit("no parked source to restore")
    shutil.rmtree(SOURCE)
    PARKED.rename(SOURCE)
    print("current source restored")


if sys.argv[1] == "old":
    park(pathlib.Path(sys.argv[2]))
elif sys.argv[1] == "restore":
    restore()
