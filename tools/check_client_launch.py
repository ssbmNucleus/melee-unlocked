#!/usr/bin/env python3
"""Direct client launches. The list only shrinks; a new one uses tools/agent_launch.py."""
# SPDX-License-Identifier: GPL-2.0-or-later

import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
ALLOW = Path(__file__).with_name("client_launch_allowlist.json")
SCAN = ("port/tests", "tools")
WRAPPERS = ("p2p_pair.py", "online_quad.py", "online_pair.py", "agent_launch.py")
FLAG_ARG = re.compile(r"""['"]--(?:hidden|headless|no-dialogs)['"]\s*[,\\\]\)]""")


def code_of(text):
    text = re.sub(r'"""[\s\S]*?"""|\'\'\'[\s\S]*?\'\'\'', "", text)
    return re.sub(r"(?m)#.*", "", text)


def direct_launch(text):
    """True when this file starts the client without the agent launcher or a wrapper that uses it."""
    code = code_of(text)
    if "launch_agent(" in code:
        return False
    if not re.search(r"subprocess\.(?:Popen|run|call)\s*\(", code):
        return False
    if not FLAG_ARG.search(code):
        return False
    if any(name in code for name in WRAPPERS):
        return False
    return True


def found():
    hits = []
    for folder in SCAN:
        for path in sorted((ROOT / folder).rglob("*.py")):
            if "__pycache__" in path.parts:
                continue
            rel = path.relative_to(ROOT).as_posix()
            if rel in {"tools/check_client_launch.py", "tools/test_runner_modes.py"}:
                continue
            if direct_launch(path.read_text(encoding="utf-8", errors="replace")):
                hits.append(rel)
    return hits


def main():
    allowed = json.loads(ALLOW.read_text(encoding="utf-8"))
    actual = found()
    failed = False
    for name in sorted(set(actual) - set(allowed)):
        failed = True
        print(f"{name}: starts the client itself. Start it with tools/agent_launch.py "
              "so the run is hidden, muted, and kept out of the player profile. "
              "The direct-launch list only shrinks.")
    for name in sorted(set(allowed) - set(actual)):
        failed = True
        print(f"{name}: no longer starts the client itself. Shrink tools/client_launch_allowlist.json.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
