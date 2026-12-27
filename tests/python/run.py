"""Run every protocol test module against one build directory.

Usage: run.py BUILD [name ...]. test_sdk.py needs the official client and has
its own make target.
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest


def main():
    os.environ["MANWISE_BUILD"] = sys.argv[1] if len(sys.argv) > 1 else "build"
    here = Path(__file__).resolve().parent
    # The first launch of a newly built program can take most of a second
    # (macOS checks it), which the timed tests would mistake for a fault.
    for program in ("manwise", "test-server", "fake-man"):
        binary = Path(os.environ["MANWISE_BUILD"]) / program
        if binary.is_file():
            subprocess.run([str(binary), "--version"], stdin=subprocess.DEVNULL, capture_output=True, timeout=60, check=False)
    sys.path.insert(0, str(here))
    wanted = sys.argv[2:]
    names = sorted(p.stem for p in here.glob("test_*.py") if p.stem != "test_sdk")
    if wanted:
        names = [n for n in names if n in wanted or n.removeprefix("test_") in wanted]
    suite = unittest.defaultTestLoader.loadTestsFromNames(names)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    # A name that matches nothing must not look like a pass.
    raise SystemExit(0 if result.wasSuccessful() and result.testsRun else 1)


if __name__ == "__main__":
    main()
