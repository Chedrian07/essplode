#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Check tools/perf/prof.py against a made-up PROFPC log."""

import subprocess
import sys
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
PROF = ROOT / "tools" / "perf" / "prof.py"
LOG = HERE / "prof.log"
MODS = HERE / "modules.txt"


def run(*args):
    return subprocess.run(
        [sys.executable, str(PROF), *map(str, args)],
        capture_output=True,
        text=True,
    )


def main():
    r = run(LOG, MODS)
    assert r.returncode == 0, r.stderr
    lines = r.stdout.splitlines()
    assert lines[0] == "samples 120", lines
    assert lines[1] == "hot spots:", lines
    spots = lines[lines.index("hot spots:") + 1:lines.index("modules:")]
    assert len(spots) == 4, spots
    assert "  41.67%        50  app.exe+0x1000" in spots[0], spots[0]
    assert "  41.67%        50  ntdll.dll+0x1000" in spots[1], spots[1]
    assert "   8.33%        10  ?+0x12345000" in spots[2], spots[2]
    assert "   8.33%        10  kernel32.dll+0x0" in spots[3], spots[3]
    mods = lines[lines.index("modules:") + 1:]
    assert mods == [
        "  41.67%        50  app.exe",
        "  41.67%        50  ntdll.dll",
        "   8.33%        10  ?",
        "   8.33%        10  kernel32.dll",
    ], mods

    r = run(LOG)
    assert r.returncode == 0, r.stderr
    assert "  41.67%        50  ?+0x140001000" in r.stdout, r.stdout
    print("prof.py ok")


if __name__ == "__main__":
    main()
