import subprocess
import sys

BASELINE_OVERRIDES = {"PRES": "new_PRES"}


def main():
    prefix = sys.argv[1]
    worst = 0
    for name in sys.argv[2:]:
        base = BASELINE_OVERRIDES.get(name, "base_" + name)
        result = subprocess.run([sys.executable, "-B", "same_record.py", base, prefix + "_" + name],
                                capture_output=True, text=True)
        last = (result.stdout.strip().splitlines() or ["(no output) " + result.stderr.strip()])[-1]
        print(name.ljust(7), last, flush=True)
        if " differ 0 " not in last + " " or result.returncode != 0:
            worst = 1
    return worst


if __name__ == "__main__":
    sys.exit(main())
