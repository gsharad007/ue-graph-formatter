"""Compare the plugin files on disk with the files opened in a Perforce changelist.

Usage: cl_coverage.py CHANGELIST
Lists plugin files that exist on disk but are not opened (excluding build output, Docs, Tools),
and opened files that are not under the plugin or the project style file.
"""
import pathlib
import subprocess
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1")
PLUGIN = ROOT / "Labrador/Plugins/Development/GraphFormatter"
SKIP = {"Intermediate", "Binaries", "Docs", "Tools", "__pycache__", "Saved", ".git", ".claude", ".vs", ".idea"}
DEPOT_ROOT = "//Labrador/main/"


def opened_files(changelist):
    result = subprocess.run(
        ["p4", "-ztag", "-F", "%depotFile%", "opened", "-c", changelist],
        capture_output=True, text=True, check=True, cwd=ROOT,
    )
    depot_files = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if not all(path.startswith(DEPOT_ROOT) for path in depot_files):
        sys.exit("an opened file is outside " + DEPOT_ROOT)
    return {(ROOT / path[len(DEPOT_ROOT):]).resolve() for path in depot_files}


def main():
    opened = opened_files(sys.argv[1])
    on_disk = {
        path.resolve()
        for path in PLUGIN.rglob("*")
        if path.is_file() and not (set(path.relative_to(PLUGIN).parts) & SKIP)
    }
    not_opened = sorted(on_disk - opened)
    outside = sorted(path for path in opened if PLUGIN.resolve() not in path.parents)
    print(f"opened {len(opened)} plugin files on disk {len(on_disk)}")
    print(f"on disk but not opened: {len(not_opened)}")
    for path in not_opened[:60]:
        print("  ", path.relative_to(ROOT.resolve()))
    print(f"opened outside the plugin: {len(outside)}")
    for path in outside:
        print("  ", path)


if __name__ == "__main__":
    main()
