"""GraphFormatter scorecard: measure, compare, find and render runs of GraphFormatter.Scorecard.

    python scorecard.py report  <run>                     per-graph and total metrics
    python scorecard.py compare <runA> <runB> [--md out]  rule A/B: per-metric better/worse
    python scorecard.py find    <run> shifted|first-root-shift [--assets-out f]
                                                       subsections the data-flow shift moved
    python scorecard.py render  <run> <graph> [--other <runB>] [--left S] [--right S] --out file.png

States are before, candidate (the full layout the safety gate judged, present only when it was
rejected or trimmed) and after. render defaults to before|after, or after|after with --other.

<graph> is a file name in the run (for example BPC_ResourceCarrier__WidgetHandling.json) or a
substring of one. Every metric is computed here from the dumped geometry, independently of the
formatter's own safety gate.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

import scorecard_metrics as metrics

SUMMED = sorted(
    (metrics.LOWER_IS_BETTER - {"displacement_mean", "displacement_max", "moved_ratio", "first_root_x_offset"})
    | {"bbox_area"}
)


def load_run(run: pathlib.Path) -> dict[str, dict]:
    manifest = json.loads((run / "manifest.json").read_text(encoding="utf-8"))
    return {name: json.loads((run / name).read_text(encoding="utf-8")) for name in manifest["graphs"]}


def graph_metrics(record: dict, state: str = "after") -> dict:
    cell = float(record.get("cell") or 128)
    result = metrics.measure(record[state], cell=cell)
    if state == "after":
        result.update(metrics.compare_states(record["before"], record["after"]))
        second = record.get("second_pass") or {}
        result["second_pass_moved"] = second.get("moved", 0) + second.get("knots", 0)
        result["status"] = record["result"]["status"]
        result["safety_rejected"] = record["result"]["safety_rejected"]
    return result


def resolve(run: dict[str, dict], name: str) -> str:
    if name in run:
        return name
    matches = [key for key in run if name.lower() in key.lower()]
    if len(matches) != 1:
        raise SystemExit(f"'{name}' matches {len(matches)} graphs: {matches[:8]}")
    return matches[0]


def positions(state: dict) -> dict:
    """Semantic node positions keyed by object name; node GUIDs change every time a Blueprint is duplicated."""
    return {n["name"]: (n["x"], n["y"]) for n in state["nodes"] if n.get("kind") in metrics.SEMANTIC_KINDS}


def total(rows: list[dict]) -> dict:
    sums = {key: sum(r.get(key) or 0 for r in rows) for key in SUMMED if key in rows[0]} if rows else {}
    ratios = [r["primary_exec_straight_ratio"] for r in rows if r.get("primary_exec_straight_ratio") is not None]
    sums["primary_exec_straight_ratio"] = sum(ratios) / len(ratios) if ratios else None
    sums["graphs"] = len(rows)
    sums["safety_rejected"] = sum(1 for r in rows if r.get("safety_rejected"))
    return sums


def command_report(args) -> int:
    run = load_run(args.run)
    rows = []
    rows_before = []
    for name, record in sorted(run.items()):
        before, after = graph_metrics(record, "before"), graph_metrics(record)
        rows.append(after)
        rows_before.append(before)
        print(
            f"{name[:60]:60s} {after['status']:10s} overlaps {before['overlaps']}->{after['overlaps']}  "
            f"under-node {before['wire_through_node']}->{after['wire_through_node']}  "
            f"crossings {before['crossings_total']}->{after['crossings_total']}  "
            f"back-data {before['backward_data']}->{after['backward_data']}  second-pass {after['second_pass_moved']}"
        )
    before_total, after_total = total(rows_before), total(rows)
    print(f"{'total':28s} {'before':>16s} {'after':>16s}")
    for key in sorted(after_total):
        b, a = before_total.get(key), after_total[key]
        fmt = (lambda v: f"{v:16.3f}" if isinstance(v, float) else f"{v!s:>16s}")
        print(f"{key:28s} {fmt(b)} {fmt(a)}")
    return 0


def command_compare(args) -> int:
    a, b = load_run(args.run_a), load_run(args.run_b)
    shared = sorted(set(a) & set(b))
    tally: dict[str, dict[str, int]] = {}
    lines = [f"# Scorecard compare\n\nA = `{args.run_a.name}`, B = `{args.run_b.name}`, {len(shared)} graphs.\n"]
    changed = []
    rows_a, rows_b = [], []
    for name in shared:
        ma, mb = graph_metrics(a[name]), graph_metrics(b[name])
        rows_a.append(ma)
        rows_b.append(mb)
        verdict = metrics.compare_metrics(ma, mb)
        for key, value in verdict.items():
            tally.setdefault(key, {"better": 0, "worse": 0, "same": 0, "n/a": 0})[value] += 1
        positions_differ = positions(a[name]["after"]) != positions(b[name]["after"])
        if positions_differ:
            better = [k for k, v in verdict.items() if v == "better"]
            worse = [k for k, v in verdict.items() if v == "worse"]
            changed.append((name, ma["status"], mb["status"], better, worse))
    lines.append("| metric | B better | B worse | same |\n|---|---|---|---|")
    for key in sorted(tally):
        t = tally[key]
        if t["better"] or t["worse"]:
            lines.append(f"| {key} | {t['better']} | {t['worse']} | {t['same']} |")
    ta, tb = total(rows_a), total(rows_b)
    lines.append("\n| total | A | B |\n|---|---|---|")
    for key in sorted(ta):
        if ta[key] != tb[key]:
            lines.append(f"| {key} | {ta[key]} | {tb[key]} |")
    lines.append(f"\n## Graphs whose layout differs ({len(changed)})\n")
    for name, sa, sb, better, worse in changed:
        lines.append(f"- `{name}` {sa} -> {sb}; B better: {', '.join(better) or '-'}; B worse: {', '.join(worse) or '-'}")
    text = "\n".join(lines) + "\n"
    if args.md:
        args.md.write_text(text, encoding="utf-8")
    print(text)
    return 0


def primary_state(record: dict) -> tuple[dict | None, str]:
    """The full layout the formatter proposed: the dumped candidate, or the result if it was accepted whole."""
    if "candidate" in record:
        return record["candidate"], "candidate (gate rejected or trimmed it)"
    diagnostics = " ".join(record["result"].get("diagnostics", []))
    if record["result"]["status"] == "Formatted" and "Primary layout was unsafe" not in diagnostics:
        return record["after"], "after (full layout accepted)"
    return None, ""


SHIFT = re.compile(r"Data-flow shift: subsection (\d+) \((.*?)\) moved right (\d+) so '(.*?)' reads '(.*?)' from subsection (\d+) forward")


def shifts(record: dict) -> list[dict]:
    """Subsections the layout core moved for data flow, from its own diagnostics."""
    found = []
    for line in record["result"].get("diagnostics", []):
        m = SHIFT.search(line)
        if m:
            found.append(
                {"subsection": int(m[1]), "root": m[2], "by": int(m[3]), "reader": m[4], "source": m[5], "from": int(m[6])}
            )
    return found


def command_find(args) -> int:
    run = load_run(args.run)
    hits = 0
    assets = set()
    for name, record in sorted(run.items()):
        moved = shifts(record)
        if args.query == "first-root-shift":
            moved = [s for s in moved if s["subsection"] == 0]
        if not moved:
            continue
        hits += 1
        assets.add(record["asset"])
        gate = "accepted" if primary_state(record)[1].startswith("after") else "rejected/trimmed by gate"
        for s in moved:
            print(
                f"{name}: subsection {s['subsection']} moved {s['by']} so {s['reader']} reads {s['source']} "
                f"(subsection {s['from']}); full layout {gate}"
            )
    print(f"{hits} graph(s) in {len(assets)} asset(s)")
    if args.assets_out:
        args.assets_out.write_text("\n".join(sorted(assets)) + "\n", encoding="utf-8")
    return 0


def command_render(args) -> int:
    run = load_run(args.run)
    name = resolve(run, args.graph)
    record = run[name]
    cell = float(record.get("cell") or 128)
    import scorecard_render

    def pick(source: dict, state: str, label: str) -> tuple[dict, str]:
        if state not in source:
            raise SystemExit(f"{label} has no '{state}' state (candidate exists only when the gate changed the layout)")
        return source[state], f"{label} {state}: {name}"

    if args.other:
        other = load_run(args.other)[name]
        left = pick(record, args.left or "after", args.run.name)
        right = pick(other, args.right or "after", args.other.name)
    else:
        left = pick(record, args.left or "before", args.run.name)
        right = pick(record, args.right or "after", args.run.name)
    path = scorecard_render.render_comparison(left, right, args.out, cell=cell)
    print(path)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("report")
    p.add_argument("run", type=pathlib.Path)
    p.set_defaults(func=command_report)
    p = sub.add_parser("compare")
    p.add_argument("run_a", type=pathlib.Path)
    p.add_argument("run_b", type=pathlib.Path)
    p.add_argument("--md", type=pathlib.Path)
    p.set_defaults(func=command_compare)
    p = sub.add_parser("find")
    p.add_argument("run", type=pathlib.Path)
    p.add_argument("query", choices=["shifted", "first-root-shift"])
    p.add_argument("--assets-out", type=pathlib.Path, help="write the matching asset paths, one per line")
    p.set_defaults(func=command_find)
    p = sub.add_parser("render")
    p.add_argument("run", type=pathlib.Path)
    p.add_argument("graph")
    p.add_argument("--other", type=pathlib.Path)
    p.add_argument("--left", choices=["before", "candidate", "after"])
    p.add_argument("--right", choices=["before", "candidate", "after"])
    p.add_argument("--out", type=pathlib.Path, required=True)
    p.set_defaults(func=command_render)
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
