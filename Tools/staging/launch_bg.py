"""Start a command detached from this shell, with its output in a log file.

Usage: launch_bg.py LOG COMMAND [ARG ...]
Prints the process id. The command keeps running after this script exits.
"""
import subprocess
import sys

DETACHED_PROCESS = 0x00000008
CREATE_NEW_PROCESS_GROUP = 0x00000200

log_path, command = sys.argv[1], sys.argv[2:]
with open(log_path, "w", encoding="utf-8") as log:
    process = subprocess.Popen(
        command,
        stdout=log,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        creationflags=DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
    )
print("started", process.pid)
