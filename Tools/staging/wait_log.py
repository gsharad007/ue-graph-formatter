"""Wait until a batch log has COUNT 'exit' lines or a non-zero exit, then print it.

Usage: wait_log.py LOG COUNT [TIMEOUT_SECONDS]
"""
import pathlib
import sys
import time

log, count = pathlib.Path(sys.argv[1]), int(sys.argv[2])
deadline = time.monotonic() + (float(sys.argv[3]) if len(sys.argv) > 3 else 3600.0)
while time.monotonic() < deadline:
    lines = log.read_text(errors="replace").splitlines() if log.exists() else []
    exits = [line for line in lines if " exit " in line]
    if len(exits) >= count or any(not line.endswith(" exit 0") for line in exits):
        break
    time.sleep(15)
print(log.read_text(errors="replace") if log.exists() else "no log")
