#!/usr/bin/env python3
"""Ratchet literal wire offsets and use of the raw game-side command API."""
# SPDX-License-Identifier: GPL-2.0-or-later

from collections import Counter
import json
from pathlib import Path
import re
import sys


GAME = Path(__file__).resolve().parents[1] / "sourceport" / "game"
ALLOWLIST = Path(__file__).with_name("wire_usage_allowlist.json")
COMMENTS_AND_LITERALS = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*' ''',
                                  re.DOTALL | re.VERBOSE)
LITERAL_INDEX = re.compile(
    r"\b((?:\w+_)?(?:payload|reply|response)|rxb|txb|msrb)\s*\[\s*"
    r"(0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*\s*\]"
)
ARRAY_DECLARATION = re.compile(r"\b(?:char|u8|uint8_t|MuRankU8)\s+$")
RAW_COMMAND = re.compile(r"\bmu_slippi_command\s*\(")
BRIDGE_FILES = {"shim/mu_entry.c", "shim/mu_online_abi.c"}


def wire_usage():
    usage = {}
    for directory in ("include", "mexft", "mods", "shim"):
        for path in sorted((GAME / directory).rglob("*")):
            if path.suffix not in {".c", ".h", ".inc"} or ".gen." in path.name:
                continue
            name = path.relative_to(GAME).as_posix()
            source = path.read_text(encoding="utf-8", errors="replace")
            source = COMMENTS_AND_LITERALS.sub(lambda m: "\n" * m[0].count("\n") + " ", source)
            matches = Counter()
            for index in LITERAL_INDEX.finditer(source):
                if not ARRAY_DECLARATION.search(source[:index.start()]):
                    matches[f"{index[1]}[{index[2]}]"] += 1
            if name not in BRIDGE_FILES:
                matches.update("mu_slippi_command" for _ in RAW_COMMAND.finditer(source))
            if matches:
                usage[name] = dict(sorted(matches.items()))
    return usage


def main():
    allowed = json.loads(ALLOWLIST.read_text(encoding="utf-8"))
    actual = wire_usage()
    for name in sorted(allowed.keys() | actual.keys()):
        before = allowed.get(name, {})
        after = actual.get(name, {})
        for token in sorted(before.keys() | after.keys()):
            old, new = before.get(token, 0), after.get(token, 0)
            if new > old:
                print(f"{name}: {token} occurs {new} times, allowed {old}. Use schema fields or typed calls.")
            elif new < old:
                print(f"{name}: shrink the wire allow-list for {token} from {old} to {new}.")
    return actual != allowed


if __name__ == "__main__":
    sys.exit(main())
