"""Per metric, count graphs that got better or worse between two scorecard runs.

Usage: metric_delta.py OLD_RUN NEW_RUN
Only graphs whose final layout differs are compared. Lower is better for every listed metric.
"""
import pathlib
import sys

import layout_sets

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "Scorecard"))
import scorecard  # noqa: E402

ROOT = pathlib.Path(layout_sets.ROOT)
LOWER_IS_BETTER = (
    "overlaps",
    "wire_through_node",
    "crossings_total",
    "backward_exec",
    "backward_data",
    "tight_gaps",
    "readability_penalty",
    "displacement_mean",
    "bbox_area",
    "second_pass_changes",
)


def by_name(run):
    return {pathlib.Path(key).name if isinstance(key, str) else key: scorecard.graph_metrics(record) for key, record in scorecard.load_run(ROOT / run).items()}


def main():
    old_run, new_run = sys.argv[1], sys.argv[2]
    changed = {name.removesuffix(".json") for name in layout_sets.layout_changes(old_run, new_run)}
    old, new = by_name(old_run), by_name(new_run)
    names = [name for name in new if str(name).removesuffix(".json") in changed and name in old]
    print(f"compared {len(names)} changed graphs")
    for metric in LOWER_IS_BETTER:
        pairs = [(old[n].get(metric), new[n].get(metric)) for n in names]
        pairs = [(a, b) for a, b in pairs if a is not None and b is not None]
        better = sum(1 for a, b in pairs if b < a)
        worse = sum(1 for a, b in pairs if b > a)
        total = sum(b - a for a, b in pairs)
        print(f"  {metric.ljust(20)} better {better:4d} worse {worse:4d} net {total:+.2f}")


if __name__ == "__main__":
    main()
