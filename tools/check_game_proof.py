#!/usr/bin/env python3
"""Floors for game tests whose runs were shortened to make the tier look faster."""
# SPDX-License-Identifier: GPL-2.0-or-later

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
# Name, file, minimum. Each was cut so the tier would finish sooner, and the shorter run
# stopped proving the match it names (rollback depth, a save still in flight, a rematch).
FLOORS = (
    ("DELAYED_FRAMES", "port/tests/p2p_pair_test.py", 3600),
    ("NATIVE_FRAMES", "port/tests/p2p_pair_test.py", 3000),
    ("FRAMES", "port/tests/skin_rematch_test.py", 4200),
    ("MELEE_TEST_REPLAY_WRITE_DELAY_MS", "port/tests/replay_save_rematch_test.py", 18000),
)


def main():
    failed = False
    for name, rel, floor in FLOORS:
        text = (ROOT / rel).read_text(encoding="utf-8")
        match = re.search(rf"{re.escape(name)}\s*=\s*\"?(\d+)", text)
        value = int(match.group(1)) if match else None
        if value is not None and value >= floor:
            continue
        failed = True
        shown = "missing" if value is None else str(value)
        print(f"{rel}: {name} is {shown}, below {floor}. "
              f"Do not shorten this run to make the game tier faster or green. Restore {name} to {floor}.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
