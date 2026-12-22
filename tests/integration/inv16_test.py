#!/usr/bin/env python3
"""INV-16: a crash between recorded tool intent and result reconciles to a single charge."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

DEMO_DIR = Path(__file__).resolve().parents[2] / "scripts" / "demo"
sys.path.insert(0, str(DEMO_DIR))


def main() -> int:
    loader = unittest.TestLoader()
    loader.testNamePatterns = ["*ambiguous*", "*ledger*", "*retry*"]
    suite = loader.discover(str(DEMO_DIR), pattern="test_demo.py", top_level_dir=str(DEMO_DIR))
    if suite.countTestCases() == 0:
        print("INV-16: no tests found", file=sys.stderr)
        return 1
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
