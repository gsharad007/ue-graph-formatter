import collections
import pathlib
import re
import sys

FINDING = re.compile(r"^(.*?):(\d+):\d+: warning: (.*)\[([^\]]+)\]$")


def main():
    log, file_name = sys.argv[1], sys.argv[2]
    lines_wanted = sys.argv[3:] if len(sys.argv) > 3 else []
    counts = collections.Counter()
    for line in pathlib.Path(log).read_text(encoding="utf-8", errors="replace").splitlines():
        match = FINDING.match(line.rstrip())
        if not match or not match.group(1).replace("\\", "/").endswith("/" + file_name):
            continue
        counts[match.group(4)] += 1
        if match.group(4) in lines_wanted:
            print(match.group(2), match.group(3).strip())
    for check, count in counts.most_common():
        print(count, check)


if __name__ == "__main__":
    main()
