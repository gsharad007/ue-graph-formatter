import datetime
import json
import pathlib
import subprocess
import sys

NAMES = ("dotnet.exe", "UnrealEditor-Cmd.exe", "UnrealEditor.exe", "cmd.exe", "python.exe")
QUERY = (
    "Get-CimInstance Win32_Process | Where-Object { @('"
    + "','".join(NAMES)
    + "') -contains $_.Name } | Select-Object ProcessId,ParentProcessId,CreationDate,CommandLine | ConvertTo-Json"
)

out = subprocess.run(["powershell", "-NoProfile", "-Command", QUERY], capture_output=True, text=True).stdout
rows = json.loads(out or "[]")
rows = rows if isinstance(rows, list) else [rows]
for row in rows:
    line = " ".join((row.get("CommandLine") or "").split())
    if "procs.py" in line:
        continue
    print(row["ProcessId"], row["ParentProcessId"], line[:240])
print("now", datetime.datetime.now())
for name in sys.argv[1:]:
    path = pathlib.Path(name)
    if path.exists():
        print(name, datetime.datetime.fromtimestamp(path.stat().st_mtime), path.stat().st_size)
