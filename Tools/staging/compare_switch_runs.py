"""Compare old-code and new-code switch runs, separating graphs that the default control run also changes.

Usage: compare_switch_runs.py
Control: sw_old_default vs run312_lane (default switches). Graphs that differ there are explained by
the intended scorecard style fix or asset edits, and are reported separately for each switch run.
"""
import subprocess
import sys

HARNESS = "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness"


def differing(old, new):
    out = subprocess.run([sys.executable, "-B", "same_output.py", old, new], cwd=HARNESS, capture_output=True, text=True).stdout
    lines = out.splitlines()
    return {line.split()[1]: line.split(" ", 2)[2] for line in lines if line.startswith("differs")}, lines[-1]


control, control_summary = differing("sw_old_default", "run312_lane")
print("control (default switches):", control_summary)
for old, new in (("sw_old_A", "sw_new_A"), ("sw_old_B", "sw_new_B"), ("sw_old_A_tidy", "sw_new_A_tidy")):
    diffs, summary = differing(old, new)
    unexplained = {name: keys for name, keys in diffs.items() if name not in control}
    print(f"{new}: {summary}; also differ in control {len(diffs) - len(unexplained)}; unexplained {len(unexplained)}")
    for name, keys in sorted(unexplained.items())[:15]:
        print("   ", name, keys)
