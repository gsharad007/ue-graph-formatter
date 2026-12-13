"""Replace lines START..END (1-based, inclusive) of a file with the text of another file, keeping the file's line endings.

Usage: splice_lines.py TARGET START END REPLACEMENT FIRST_LINE_PREFIX LAST_LINE_PREFIX
Refuses when line START does not start with FIRST_LINE_PREFIX or line END does not start with LAST_LINE_PREFIX
(both compared after stripping leading whitespace).
"""
import pathlib
import sys

target = pathlib.Path(sys.argv[1])
start, end = int(sys.argv[2]), int(sys.argv[3])
replacement = pathlib.Path(sys.argv[4]).read_bytes().decode("utf-8")
first_prefix, last_prefix = sys.argv[5], sys.argv[6]
raw = target.read_bytes()
bom = raw.startswith(b"\xef\xbb\xbf")
text = raw.decode("utf-8-sig")
eol = "\r\n" if "\r\n" in text else "\n"
lines = text.split(eol)
if not lines[start - 1].lstrip().startswith(first_prefix):
    sys.exit(f"line {start} is {lines[start - 1]!r}")
if not lines[end - 1].lstrip().startswith(last_prefix):
    sys.exit(f"line {end} is {lines[end - 1]!r}")
new_lines = replacement.replace("\r\n", "\n").rstrip("\n").split("\n")
lines[start - 1:end] = new_lines
out = eol.join(lines).encode("utf-8")
target.write_bytes((b"\xef\xbb\xbf" if bom else b"") + out)
print("replaced", end - start + 1, "lines with", len(new_lines))
