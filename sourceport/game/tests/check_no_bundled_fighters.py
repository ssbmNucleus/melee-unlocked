#!/usr/bin/env python3
"""Fail if fighter plugin sources (*/mexft.txt) reappear under sourceport/game/mexft/."""
# SPDX-License-Identifier: GPL-2.0-or-later

from pathlib import Path
import sys
import tempfile

FIGHTERS_REPO = "fighter-plugins"


def find_bundled_fighters(mexft_dir: Path) -> list[Path]:
    return sorted(p.relative_to(mexft_dir) for p in mexft_dir.rglob("mexft.txt") if p.is_file())


def format_error(found: list[Path]) -> str:
    names = ", ".join(p.as_posix() for p in found)
    return (
        f"Bundled fighter manifest(s) found under sourceport/game/mexft/: {names}. "
        f"Fighter plugin sources belong in an external folder such as {FIGHTERS_REPO}, not the client repo; "
        "build them from an external checkout with -DMEXFT_FIGHTERS_DIR=<path>."
    )


def self_test() -> None:
    with tempfile.TemporaryDirectory(prefix="mu_no_bundled_fighters_") as tmp:
        root = Path(tmp)
        (root / "common").mkdir()
        (root / "common" / "helper.c").write_text("", encoding="ascii")
        assert find_bundled_fighters(root) == [], "empty/common directory must pass"
        (root / "wolf").mkdir()
        (root / "wolf" / "mexft.txt").write_text("name Wolf\nfile PlWf.dat\n", encoding="ascii")
        found = find_bundled_fighters(root)
        assert [p.as_posix() for p in found] == ["wolf/mexft.txt"], found
        msg = format_error(found)
        assert FIGHTERS_REPO in msg and "MEXFT_FIGHTERS_DIR" in msg, msg


def main(argv: list[str]) -> int:
    self_test()
    if len(argv) != 2:
        sys.stderr.write(f"usage: {argv[0]} <path to sourceport/game/mexft>\n")
        return 2
    mexft_dir = Path(argv[1])
    if not mexft_dir.is_dir():
        sys.stderr.write(f"missing mexft directory: {mexft_dir}\n")
        return 1
    found = find_bundled_fighters(mexft_dir)
    if found:
        sys.stderr.write(format_error(found) + "\n")
        return 1
    print("no bundled fighter manifests under sourceport/game/mexft/")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
