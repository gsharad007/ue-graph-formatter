import pathlib
import sys


def main():
    path = pathlib.Path(sys.argv[1])
    ranges = [tuple(int(part) for part in item.split("-")) for item in sys.argv[2:]]
    data = path.read_bytes().decode("utf-8")
    newline = "\r\n" if "\r\n" in data else "\n"
    lines = data.split(newline)
    stripped = 0
    for start, end in sorted(ranges, reverse=True):
        first, last = lines[start - 1], lines[end - 1]
        if not (first.startswith("static ") or first.startswith("[[nodiscard]]") or first.startswith("struct ")):
            raise SystemExit(f"range {start}-{end} starts with: {first}")
        if last != "}" and last != "};":
            raise SystemExit(f"range {start}-{end} ends with: {last}")
        for index in range(start - 1, end):
            if lines[index].startswith("static "):
                lines[index] = lines[index][len("static "):]
                stripped += 1
        lines[end:end] = ["} // namespace"]
        lines[start - 1:start - 1] = ["namespace", "{"]
    path.write_bytes(newline.join(lines).encode("utf-8"))
    print("wrapped", len(ranges), "ranges; removed static from", stripped, "lines")


if __name__ == "__main__":
    main()
