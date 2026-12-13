"""List the largest entries in the user Temp folder with their age, or delete entries older than a cutoff.

Usage: temp_report.py [--delete-older-than-hours N]
Without the flag nothing is deleted. Entries that are in use are skipped.
"""
import os
import pathlib
import shutil
import sys
import time

TEMP = pathlib.Path.home() / "AppData/Local/Temp"


def size_and_newest(path):
    if path.is_file():
        stat = path.stat()
        return stat.st_size, stat.st_mtime
    total = 0
    newest = path.stat().st_mtime
    for root, _, files in os.walk(path, onerror=lambda error: None):
        for name in files:
            try:
                stat = os.lstat(os.path.join(root, name))
            except OSError:
                continue
            total += stat.st_size
            newest = max(newest, stat.st_mtime)
    return total, newest


def main():
    cutoff_hours = None
    if "--delete-older-than-hours" in sys.argv:
        cutoff_hours = float(sys.argv[sys.argv.index("--delete-older-than-hours") + 1])
    now = time.time()
    rows = []
    for entry in TEMP.iterdir():
        try:
            size, newest = size_and_newest(entry)
        except OSError:
            continue
        rows.append((size, (now - newest) / 3600.0, entry))
    rows.sort(reverse=True)
    freed = 0
    for size, age_hours, entry in rows[:25]:
        print(f"{size / 2**30:7.2f} GB  {age_hours:7.1f} h  {entry.name}")
    if cutoff_hours is None:
        print("total", round(sum(row[0] for row in rows) / 2**30, 2), "GB in", len(rows), "entries")
        return
    for size, age_hours, entry in rows:
        if age_hours < cutoff_hours:
            continue
        try:
            if entry.is_dir():
                shutil.rmtree(entry)
            else:
                entry.unlink()
            freed += size
        except OSError:
            pass
    print("freed", round(freed / 2**30, 2), "GB")


main()
