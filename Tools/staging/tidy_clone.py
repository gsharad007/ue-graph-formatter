import concurrent.futures
import json
import pathlib
import re
import subprocess
import sys

REPO = pathlib.Path("S:/lab-main-noraw-1")
DATABASE = REPO / ".analysis/clang-tidy/compile-databases/labradoreditor-win64-development/compile_commands.json"
TEMPLATE_FILE = "S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
OUT_DIR = REPO / "Labrador/Saved/GraphFormatterHarness/tidydb"
TIDY = "C:/Program Files/Microsoft Visual Studio/18/Insiders/VC/Tools/Llvm/x64/bin/clang-tidy.exe"
HEADER_FILTER = r".*[\\/](Labrador[\\/]Plugins[\\/]Development[\\/]GraphFormatter[\\/]Source[\\/].*)"
PLUGIN_MARK = "GraphFormatter/Source/"
FINDING = re.compile(r"^(.*?):(\d+):\d+: (warning|error): (.*)\[([^\]]+)\]$")


def template_command():
    marker = '"file": "' + TEMPLATE_FILE + '"'
    with DATABASE.open("r", encoding="utf-8") as handle:
        found = False
        for line in handle:
            if found:
                key, value = line.strip().rstrip(",").split(":", 1)
                if key.strip('"') != "command":
                    raise SystemExit("unexpected key after file: " + key)
                return json.loads(value)
            found = marker in line
    raise SystemExit("template entry not found")


def entry_for(command, target):
    stem = pathlib.Path(TEMPLATE_FILE).name
    name = pathlib.Path(target).name
    text = command.replace(TEMPLATE_FILE, target).replace(stem + ".obj", name + ".obj").replace(stem + ".d", name + ".d")
    return {"file": target, "command": text, "directory": "S:/lab-main-noraw-1/Engine/Source"}


def run_one(target):
    result = subprocess.run([TIDY, target, "-p", str(OUT_DIR), "--header-filter=" + HEADER_FILTER,
                             "--extra-arg-before=--driver-mode=cl", "--extra-arg=-Wno-unused-command-line-argument"],
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    output = result.stdout + result.stderr
    (OUT_DIR / (pathlib.Path(target).name + ".log")).write_text(output, encoding="utf-8")
    errors, analyzer, plugin_warnings = [], [], 0
    for line in output.splitlines():
        match = FINDING.match(line.rstrip())
        if line.find(" error: ") >= 0 and not match:
            errors.append(line)
        if not match:
            continue
        path, row, kind, message, check = match.groups()
        in_plugin = PLUGIN_MARK in path.replace("\\", "/")
        if kind == "error":
            errors.append(line)
        elif in_plugin:
            plugin_warnings += 1
            if check.startswith("clang-analyzer"):
                analyzer.append(path.replace("\\", "/").split(PLUGIN_MARK)[-1] + ":" + row + " " + check + " " + message.strip())
    return target, result.returncode, errors, analyzer, plugin_warnings


def main():
    args = sys.argv[1:]
    jobs = 1
    if args and args[0].startswith("--jobs="):
        jobs = int(args.pop(0).split("=", 1)[1])
    if args and args[0].startswith("@"):
        args = [line.strip() for line in pathlib.Path(args[0][1:]).read_text(encoding="utf-8").splitlines() if line.strip()]
    targets = [str(pathlib.Path(arg).resolve()).replace("\\", "/") for arg in args]
    if not targets:
        raise SystemExit("usage: tidy_clone.py [--jobs=N] FILE...|@LIST")
    command = template_command()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    (OUT_DIR / "compile_commands.json").write_text(json.dumps([entry_for(command, t) for t in targets], indent=1), encoding="utf-8")
    worst = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for target, code, errors, analyzer, plugin_warnings in pool.map(run_one, targets):
            print(pathlib.Path(target).name, "exit", code, "errors", len(errors), "analyzer", len(analyzer), "plugin-warnings", plugin_warnings, flush=True)
            for line in errors[:10] + analyzer:
                print("  " + line, flush=True)
            if errors or code != 0:
                worst = 1
    return worst


if __name__ == "__main__":
    sys.exit(main())
