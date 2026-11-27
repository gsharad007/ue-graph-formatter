"""Run run_scorecard.py for the asset paths listed one per line in a file.

    python run_assets_file.py <assets.txt> --out <dir> [run_scorecard options...]
"""

import pathlib
import subprocess
import sys

if len(sys.argv) < 3:
    sys.exit(__doc__)
assets = [line.strip() for line in pathlib.Path(sys.argv[1]).read_text(encoding="utf-8").splitlines() if line.strip()]
script = pathlib.Path(__file__).with_name("run_scorecard.py")
sys.exit(subprocess.call([sys.executable, "-I", "-B", str(script), *sys.argv[2:], "--assets", *assets]))
