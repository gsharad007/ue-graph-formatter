"""Overlap, press-two and safety counts for scorecard runs.

Usage: run_totals.py RUN ...
"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "Scorecard"))
import scorecard  # noqa: E402

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")

for name in sys.argv[1:]:
    run = scorecard.load_run(ROOT / name)
    rows = [scorecard.graph_metrics(record) for record in run.values()]
    overlaps = sum(1 for row in rows if (row.get("overlaps") or 0) > 0)
    press_two = sum(1 for row in rows if (row.get("second_pass_changes") or 0) > 0)
    unevaluated = sum(1 for row in rows if row.get("second_pass_changes") is None)
    rejected = sum(1 for row in rows if row.get("safety_rejected"))
    print(f"{name}: graphs {len(rows)} with-overlaps {overlaps} press-two-changes {press_two} "
          f"press-two-not-evaluated {unevaluated} safety-rejected {rejected}")
