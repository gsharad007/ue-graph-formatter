"""Run GraphFormatter.Scorecard in a headless UnrealEditor-Cmd and wait for it to finish.

    python run_scorecard.py --out <dir> (--assets /Game/X.X ... | --assets-file <txt> | --paths /Game/Dir ...)
                            [--rule SubsectionDataFlow=ShiftRight ...] [--route 0|1] [--limit N]

Source assets are never modified; the editor formats transient copies only.
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[6]
EDITOR = REPO / "Engine" / "Binaries" / "Win64" / "UnrealEditor-Cmd.exe"
PROJECT = REPO / "Labrador" / "Labrador.uproject"


def main() -> int:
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
    parser.add_argument("--cvar", action="append", default=[], help="Name=Value console variable set before the run")
    args = parser.parse_args()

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
    cvars = [" ".join(cvar.split("=", 1)) for cvar in args.cvar]
    log = out / "editor.log"
    argv = [
        str(EDITOR),
        str(PROJECT),
        "-ExecCmds=" + "".join(c + "," for c in cvars) + " ".join(command) + ";Quit",
        f"-AbsLog={log}",
        "-Unattended",
        "-nopause",
        "-nosound",
        "-nosplash",
        "-nocontentbrowser",
    ]
    print("".join(c + ", " for c in cvars) + " ".join(command), flush=True)
    try:
        subprocess.run(argv, check=False, timeout=args.timeout, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        print(f"timed out after {args.timeout}s; see {log}", file=sys.stderr)
        return 2
    text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    summary = [line for line in text.splitlines() if "Scorecard:" in line and ("wrote" in line or "Error" in line or "invalid" in line)]
    for line in summary:
        print(line.split("LogGraphFormatter:", 1)[-1].strip())
    return 0 if any("wrote" in line for line in summary) else 1


if __name__ == "__main__":
    sys.exit(main())
