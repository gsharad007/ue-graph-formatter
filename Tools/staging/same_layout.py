"""Like same_record.py, but also ignore the 'rules' label so runs with different override strings compare.

Usage: same_layout.py RUN_A RUN_B
"""
import glob
import os
import sys

import same_record

ROOT = same_record.ROOT
a, b = sys.argv[1], sys.argv[2]
same = differ = 0
for path in sorted(glob.glob(ROOT + b + "/*.json")):
    name = os.path.basename(path)
    keys = [k for k in same_record.differing_keys(same_record.load(ROOT + a + "/" + name), same_record.load(path))
            if k != "rules"]
    if keys:
        differ += 1
        print("differs", name, keys)
    else:
        same += 1
print("files", same + differ, "same", same, "differ", differ)
