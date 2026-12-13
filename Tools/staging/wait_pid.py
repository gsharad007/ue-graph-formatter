"""Wait for a process to exit, then run a command.

Usage: wait_pid.py PID COMMAND [ARG ...]
"""
import subprocess
import sys
import time

pid, command = sys.argv[1], sys.argv[2:]
while pid in subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"], capture_output=True, text=True).stdout:
    time.sleep(10)
sys.exit(subprocess.run(command).returncode)
