"""Run GraphFormatter.Scorecard in a headless UnrealEditor-Cmd and wait for it to finish.

    python run_scorecard.py --out <dir> (--assets /Game/X.X ... | --assets-file <txt> | --paths /Game/Dir ...)
                            [--rule SubsectionDataFlow=ShiftRight ...] [--route 0|1] [--limit N]

Source assets are never modified; the editor formats transient copies only.

Exit 0 only when the editor exited 0, the log has the summary line, this run wrote manifest.json (changed
since launch, not older than the start), the manifest is an object whose "graphs" list has as many files as
the log reports, it reports no failed write, and every graph file it lists exists; 1 otherwise; 2 on timeout.
A run that wrote 0 graphs passes and prints EMPTY.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys
import time

REPO = pathlib.Path(__file__).resolve().parents[6]
EDITOR = REPO / "Engine" / "Binaries" / "Win64" / "UnrealEditor-Cmd.exe"
PROJECT = REPO / "Labrador" / "Labrador.uproject"
SUMMARY = re.compile(r"Scorecard: wrote (\d+) graph\(s\) from \d+ asset\(s\)")
ERROR = re.compile(r"LogGraphFormatter: Error: (?:GraphFormatter\.)?Scorecard")
MTIME_SLACK_SECONDS = 2.0


def logged_graph_count(lines: list[str]) -> int | None:
    """The graph count of the last summary line, or None without one."""
    counts = [int(match[1]) for match in map(SUMMARY.search, lines) if match]
    return counts[-1] if counts else None


def file_signature(path: pathlib.Path) -> tuple[int, int] | None:
    try:
        stat = path.stat()
    except OSError:
        return None
    return stat.st_mtime_ns, stat.st_size


def written_by_this_run(path: pathlib.Path, started: float, previous: tuple[int, int] | None) -> bool:
    signature = file_signature(path)
    if signature is None or signature == previous or not path.is_file():
        return False
    return signature[0] / 1e9 >= started - MTIME_SLACK_SECONDS


def manifest_problems(manifest: object, out: pathlib.Path, logged: int | None) -> list[str]:
    path = out / "manifest.json"
    if not isinstance(manifest, dict):
        return [f"{path} is not a JSON object"]
    graphs = manifest.get("graphs")
    if not isinstance(graphs, list) or not all(isinstance(name, str) for name in graphs):
        return [f"{path} has no 'graphs' list of file names"]
    problems = []
    failed = manifest.get("write_failed_files") or []
    count = manifest.get("write_failed") or len(failed)
    if count:
        problems.append(f"{count} graph file(s) could not be written: {failed[:5]}")
    if logged is not None and logged != len(graphs):
        problems.append(f"the log reports {logged} graph(s) but the manifest lists {len(graphs)}")
    missing = [name for name in graphs if not (out / name).is_file()]
    if missing:
        problems.append(f"{len(missing)} graph file(s) listed in the manifest are missing: {missing[:5]}")
    return problems


def check_run(
    out: pathlib.Path, log: pathlib.Path, started: float, returncode: int = 0, previous: tuple[int, int] | None = None
) -> int:
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    lines = text.splitlines()
    summary = [line for line in lines if "Scorecard:" in line and ("wrote" in line or "Error" in line or "invalid" in line)]
    for line in summary:
        print(line.split("LogGraphFormatter:", 1)[-1].strip())
    problems = [] if returncode == 0 else [f"the editor exited with code {returncode}"]
    logged = logged_graph_count(lines)
    if logged is None:
        problems.append(f"{log} has no 'Scorecard: wrote' summary")
    errors = sum(1 for line in lines if ERROR.search(line))
    if errors:
        problems.append(f"{errors} scorecard error line(s) in {log}")
    manifest_path = out / "manifest.json"
    if not written_by_this_run(manifest_path, started, previous):
        problems.append(f"this run wrote no {manifest_path}")
    else:
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            problems.append(f"{manifest_path} is unreadable: {error}")
        else:
            problems += manifest_problems(manifest, out, logged)
    for problem in problems:
        print(f"FAILED: {problem}", file=sys.stderr)
    if not problems and logged == 0:
        print(f"EMPTY: this run wrote 0 graphs to {out}")
    return 1 if problems else 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True, type=pathlib.Path)
    parser.add_argument("--assets", nargs="*", default=[])
    parser.add_argument("--assets-file", type=pathlib.Path, help="one object path per line; non-graph assets are skipped")
    parser.add_argument("--paths", nargs="*", default=[])
    parser.add_argument("--rule", action="append", default=[], help="Rule=Value without spaces")
    parser.add_argument("--route", type=int, choices=(0, 1))
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--routing-budget", type=int, help="K2RoutingPlanningWorkBudget; default 1000000")
    parser.add_argument(
        "--geometry",
        choices=("detached", "persisted"),
        default="detached",
        help="detached: 1:1 node widget sizes (default); persisted: saved sizes or 160x80",
    )
    parser.add_argument("--timeout", type=int, default=7200, help="seconds")
    parser.add_argument("--mode", choices=("canonical", "preserve"), default="canonical")
    parser.add_argument("--edit", action="store_true", help="after press two, delete one stacked input and format again")
    parser.add_argument("--edit-exec", action="store_true",
                        help="after press two, delete one plain exec node at the start of a branch arm, link past it, format again")
    parser.add_argument("--cvar", action="append", default=[], help="Name=Value console variable set before the run")
    args = parser.parse_args(argv)

    if not args.assets and not args.paths and not args.assets_file:
        parser.error("give --assets, --assets-file or --paths")
    assets_file = args.assets_file.resolve().as_posix() if args.assets_file else ""
    for value in [*args.assets, *args.paths, *args.rule, *args.cvar, assets_file]:
        if any(character in value for character in " ,;+"):
            parser.error(f"'{value}' must not contain spaces, ',', ';' or '+'")

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    command = [f"GraphFormatter.Scorecard Out={out.as_posix()}"]
    if args.assets:
        command.append("Assets=" + "+".join(args.assets))
    if assets_file:
        command.append("AssetsFile=" + assets_file)
    if args.paths:
        command.append("Paths=" + "+".join(args.paths))
    if args.rule:
        command.append("Rules=" + "+".join(args.rule))
    if args.route is not None:
        command.append(f"Route={args.route}")
    if args.limit:
        command.append(f"Limit={args.limit}")
    if args.routing_budget:
        command.append(f"RoutingBudget={args.routing_budget}")
    command.append(f"Geometry={args.geometry}")
    command.append(f"Mode={args.mode}")
    if args.edit_exec:
        command.append("Edit=2")
    elif args.edit:
        command.append("Edit=1")
    cvars = [" ".join(cvar.split("=", 1)) for cvar in args.cvar]
    log = out / "editor.log"
    editor_argv = [
        str(EDITOR),
        str(PROJECT),
        "-ExecCmds=" + "".join(c + "," for c in cvars) + " ".join(command) + ";Quit",
        f"-AbsLog={log}",
        "-Unattended",
        "-nopause",
        "-nosound",
        "-nosplash",
        "-nocontentbrowser",
        "-RenderOffScreen",
    ]
    print("".join(c + ", " for c in cvars) + " ".join(command), flush=True)
    previous = file_signature(out / "manifest.json")
    started = time.time()
    try:
        completed = subprocess.run(
            editor_argv, check=False, timeout=args.timeout, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        )
    except subprocess.TimeoutExpired:
        print(f"timed out after {args.timeout}s; see {log}", file=sys.stderr)
        return 2
    return check_run(out, log, started, completed.returncode, previous)


if __name__ == "__main__":
    sys.exit(main())
