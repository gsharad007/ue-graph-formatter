"""GraphFormatter scorecard: measure, compare, find and render runs of GraphFormatter.Scorecard.

    python scorecard.py report  <run>                     per-graph and total metrics
    python scorecard.py compare <runA> <runB> [--md out]  rule A/B: per-metric better/worse
    python scorecard.py find    <run> shifted|first-root-shift [--assets-out f]
                                                       subsections the data-flow shift moved
    python scorecard.py render  <run> <graph> [--other <runB>] [--left S] [--right S] --out file.png
    python scorecard.py render-all <run> [--out dir] [--jobs N]  before|after PNG per graph + index.csv/html

States are before, candidate (the full layout the safety gate judged, present only when it was
rejected or trimmed) and after. render defaults to before|after, or after|after with --other.

<graph> is a file name in the run (for example BPC_ResourceCarrier__WidgetHandling.json) or a
substring of one. Every metric is computed here from the dumped geometry, independently of the
formatter's own safety gate.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import csv
import html
import json
import os
import pathlib
import re
import sys

import scorecard_metrics as metrics

SUMMED = sorted(
    (metrics.LOWER_IS_BETTER - {"displacement_mean", "displacement_max", "moved_ratio", "first_root_x_offset"})
    | {"bbox_area"}
)


def load_run(run: pathlib.Path) -> dict[str, dict]:
    if not run.is_dir():
        raise SystemExit(f"run {run} does not exist")
    manifest_path = run / "manifest.json"
    if manifest_path.exists():
        names = json.loads(manifest_path.read_text(encoding="utf-8"))["graphs"]
    else:
        names = sorted(path.name for path in run.glob("*.json"))
    return {name: json.loads((run / name).read_text(encoding="utf-8")) for name in names}


def second_pass_changes(record: dict | None) -> int | None:
    """None (not evaluated) unless the record has after, second and a second press that formatted."""
    if not isinstance(record, dict):
        return None
    second = record.get("second_pass") or {}
    if second.get("status") not in ("Formatted", "NoChanges"):
        return None
    return metrics.second_pass_changes(record.get("after"), record.get("second"))


def graph_metrics(record: dict, state: str = "after") -> dict:
    cell = float(record.get("cell") or 128)
    result = metrics.measure(record[state], cell=cell)
    if state == "after":
        result.update(metrics.compare_states(record["before"], record["after"]))
        result["second_pass_changes"] = second_pass_changes(record)
        result["status"] = record["result"]["status"]
        result["safety_rejected"] = record["result"]["safety_rejected"]
    return result


def _identity_index(run: dict[str, dict]) -> dict[str, str] | None:
    index: dict[str, str] = {}
    for name in sorted(run):
        identity = run[name].get("graph_path")
        if not identity:
            return None
        if identity in index:
            print(f"warning: {name} and {index[identity]} both record {identity}; joining {index[identity]}", file=sys.stderr)
            continue
        index[identity] = name
    return index


def join_runs(a: dict[str, dict], b: dict[str, dict]) -> tuple[list[tuple[str, str]], str]:
    """(file in A, file in B) pairs of the same graph, sorted by A's file name, and the join key used.

    File names repeat for same-named assets and graphs and their __N suffixes follow run order, so runs are
    joined on each record's graph_path (full object path). Runs written before graph_path existed are
    joined on file name.
    """
    index_a, index_b = _identity_index(a), _identity_index(b)
    if index_a is None or index_b is None:
        return [(name, name) for name in sorted(set(a) & set(b))], "file name"
    return sorted((index_a[key], index_b[key]) for key in set(index_a) & set(index_b)), "graph_path"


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


def _shown(value) -> str:
    return "not evaluated" if value is None else str(value)


def _sum_evaluated(values: list) -> float | None:
    """Sum of the evaluated values; None when no row was evaluated, so an empty column never reads as zero."""
    numbers = [v for v in values if isinstance(v, (int, float))]
    return sum(numbers) if numbers else None


def total(rows: list[dict]) -> dict:
    sums = {key: _sum_evaluated([r.get(key) for r in rows]) for key in SUMMED if key in rows[0]} if rows else {}
    ratios = [r["primary_exec_straight_ratio"] for r in rows if r.get("primary_exec_straight_ratio") is not None]
    sums["primary_exec_straight_ratio"] = sum(ratios) / len(ratios) if ratios else None
    sums["graphs"] = len(rows)
    sums["safety_rejected"] = sum(1 for r in rows if r.get("safety_rejected"))
    sums["second_pass_not_evaluated"] = sum(1 for r in rows if "second_pass_changes" in r and r["second_pass_changes"] is None)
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
            f"back-data {before['backward_data']}->{after['backward_data']}  second-pass {_shown(after['second_pass_changes'])}"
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
    shared, joined_by = join_runs(a, b)
    tally: dict[str, dict[str, int]] = {}
    lines = [
        f"# Scorecard compare\n\nA = `{args.run_a.name}`, B = `{args.run_b.name}`, {len(shared)} graphs.\n",
        f"Joined by {joined_by}; {len(a) - len(shared)} graph(s) of A and {len(b) - len(shared)} of B unmatched.\n",
    ]
    changed = []
    rows_a, rows_b = [], []
    for name, name_b in shared:
        ma, mb = graph_metrics(a[name]), graph_metrics(b[name_b])
        rows_a.append(ma)
        rows_b.append(mb)
        verdict = metrics.compare_metrics(ma, mb)
        for key, value in verdict.items():
            tally.setdefault(key, {"better": 0, "worse": 0, "same": 0, "n/a": 0})[value] += 1
        positions_differ = positions(a[name]["after"]) != positions(b[name_b]["after"])
        if positions_differ:
            better = [k for k, v in verdict.items() if v == "better"]
            worse = [k for k, v in verdict.items() if v == "worse"]
            shown = f"`{name}`" if name == name_b else f"`{name}` (B: `{name_b}`)"
            changed.append((shown, ma["status"], mb["status"], better, worse))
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
    for shown, sa, sb, better, worse in changed:
        lines.append(f"- {shown} {sa} -> {sb}; B better: {', '.join(better) or '-'}; B worse: {', '.join(worse) or '-'}")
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


def render_side(record: dict, state: str, run_name: str, file_name: str) -> tuple[dict, str, float]:
    """One render panel: the record's state, titled with its own run and file name, drawn with its own cell."""
    if state not in record:
        raise SystemExit(f"{run_name} has no '{state}' state (candidate exists only when the gate changed the layout)")
    return record[state], f"{run_name} {state}: {file_name}", float(record.get("cell") or 128)


def command_render(args) -> int:
    run = load_run(args.run)
    name = resolve(run, args.graph)
    record = run[name]
    import scorecard_render

    if args.other:
        other_run = load_run(args.other)
        other_name = dict(join_runs(run, other_run)[0]).get(name)
        if other_name is None:
            raise SystemExit(f"{args.other.name} has no graph matching {name}")
        left = render_side(record, args.left or "after", args.run.name, name)
        right = render_side(other_run[other_name], args.right or "after", args.other.name, other_name)
    else:
        left = render_side(record, args.left or "before", args.run.name, name)
        right = render_side(record, args.right or "after", args.run.name, name)
    path = scorecard_render.render_comparison(left, right, args.out, cell=left[2])
    print(path)
    return 0


INDEX_COLUMNS = (
    "readability_penalty",
    "overlaps",
    "wire_through_node",
    "crossings_total",
    "backward_data",
    "backward_exec",
    "long_wires",
    "tight_gaps",
    "knots_total",
    "bbox_area",
)


def _render_one(job: tuple[str, str, str]) -> dict:
    record_path, out_path, name = job
    import scorecard_render

    record = json.loads(pathlib.Path(record_path).read_text(encoding="utf-8"))
    cell = float(record.get("cell") or 128)
    before, after = graph_metrics(record, "before"), graph_metrics(record)
    scorecard_render.render_comparison(
        (record["before"], f"before: {name}"), (record["after"], f"after: {name}"), pathlib.Path(out_path), cell=cell
    )
    row = {"graph": name, "asset": record["asset"], "status": after["status"], "image": pathlib.Path(out_path).name}
    row["second_pass_changes"] = after["second_pass_changes"]
    row["message"] = record["result"].get("message", "") if after["status"] not in ("Formatted", "NoChanges") else ""
    for key in INDEX_COLUMNS:
        row[f"{key}_before"], row[f"{key}_after"] = before.get(key), after.get(key)
    return row


def command_render_all(args) -> int:
    names = json.loads((args.run / "manifest.json").read_text(encoding="utf-8"))["graphs"]
    out = (args.out or args.run / "renders").resolve()
    out.mkdir(parents=True, exist_ok=True)
    jobs = [(str(args.run / name), str(out / (pathlib.Path(name).stem + ".png")), name) for name in names]
    rows, failures = [], []
    with concurrent.futures.ProcessPoolExecutor(max_workers=args.jobs or os.cpu_count()) as pool:
        futures = {pool.submit(_render_one, job): job[2] for job in jobs}
        for done, future in enumerate(concurrent.futures.as_completed(futures), 1):
            try:
                rows.append(future.result())
            except Exception as error:  # noqa: BLE001
                failures.append(f"{futures[future]}: {error!r}")
            if done % 250 == 0:
                print(f"{done}/{len(jobs)}", flush=True)
    rows.sort(key=lambda r: (r["readability_penalty_after"] or 0) - (r["readability_penalty_before"] or 0))
    with (out / "index.csv").open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(rows[0]) if rows else ["graph"])
        writer.writeheader()
        writer.writerows(rows)
    cells = "".join(f"<th>{html.escape(k)}</th>" for k in ("graph", "status", *INDEX_COLUMNS))
    lines = [
        "<!doctype html><meta charset=utf-8><title>GraphFormatter scorecard</title>",
        "<style>body{background:#222;color:#ddd;font:13px sans-serif}td,th{padding:2px 6px;border-bottom:1px solid #333}"
        "a{color:#8cf}img{max-width:100%;display:none}tr.open img{display:block}</style>",
        f"<p>{len(rows)} graphs from {html.escape(str(args.run))}; sorted by readability change, best first. "
        "Values are before \u2192 after. Click a row to show its image.</p>",
        f"<table><tr>{cells}</tr>",
    ]
    for row in rows:
        values = "".join(
            f"<td>{_fmt(row[f'{k}_before'])} \u2192 {_fmt(row[f'{k}_after'])}</td>" for k in INDEX_COLUMNS
        )
        image = html.escape(row["image"])
        lines.append(
            f"<tr onclick=\"this.nextSibling.classList.toggle('open')\"><td><a href='{image}'>{html.escape(row['graph'])}</a>"
            f"</td><td title='{html.escape(row['message'])}'>{row['status']}</td>{values}</tr>"
            f"<tr><td colspan={2 + len(INDEX_COLUMNS)}><img loading=lazy src='{image}'></td></tr>"
        )
    lines.append("</table>")
    (out / "index.html").write_text("\n".join(lines), encoding="utf-8")
    print(f"rendered {len(rows)}/{len(jobs)} to {out}")
    for failure in failures:
        print("FAILED", failure)
    return 1 if failures else 0


def _fmt(value) -> str:
    return f"{value:.0f}" if isinstance(value, float) else str(value)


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
    p.add_argument("--left", choices=["before", "candidate", "after", "second"])
    p.add_argument("--right", choices=["before", "candidate", "after", "second"])
    p.add_argument("--out", type=pathlib.Path, required=True)
    p.set_defaults(func=command_render)
    p = sub.add_parser("render-all")
    p.add_argument("run", type=pathlib.Path)
    p.add_argument("--out", type=pathlib.Path, help="default <run>/renders")
    p.add_argument("--jobs", type=int, default=0)
    p.set_defaults(func=command_render_all)
    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
