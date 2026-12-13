"""Wait until no UnrealBuildTool or Build.bat process is running, or until the time limit.

Usage: wait_for_ubt.py [MAX_MINUTES]
"""
import subprocess
import sys
import time

MARKERS = ("UnrealBuildTool.dll", "Build.bat")


def busy():
    listing = subprocess.run(
        ["wmic", "process", "where", "name='dotnet.exe' or name='cmd.exe'", "get", "CommandLine"],
        capture_output=True,
        text=True,
    ).stdout
    return any(marker in listing for marker in MARKERS)


limit = time.time() + 60 * float(sys.argv[1] if len(sys.argv) > 1 else 60)
while busy():
    if time.time() > limit:
        print("still busy")
        sys.exit(1)
    time.sleep(15)
print("free")
