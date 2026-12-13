import re
import sys


def statements(text):
    flat = re.sub(r"\s+", " ", text)
    found = re.findall(r"((?:LayoutSettings\.)?\w+ = [^;]+;)", flat)
    return sorted(s.strip() for s in found)


def main():
    path, start, end, staged = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
    with open(path, encoding="utf-8") as handle:
        old = "".join(handle.readlines()[start - 1:end])
    with open(staged, encoding="utf-8") as handle:
        new = handle.read()
    old_set, new_set = statements(old), statements(new)
    print("old", len(old_set), "new", len(new_set))
    for line in sorted(set(old_set) - set(new_set)):
        print("only old:", line)
    for line in sorted(set(new_set) - set(old_set)):
        print("only new:", line)


main()
