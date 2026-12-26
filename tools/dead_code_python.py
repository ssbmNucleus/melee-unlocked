#!/usr/bin/env python3
"""Report unused Python names using Vulture and Ruff without editing sources."""

import json
import os
from pathlib import Path
import subprocess

from vulture import Vulture
from vulture.utils import ExitCode

from dead_code_common import REPORTS, ROOT, first_party_files, local_tool, save_json


def main():
    os.chdir(ROOT)
    paths = [name for name in first_party_files("tools", "port/tests") if name.endswith(".py")]
    vulture = Vulture()
    vulture.scavenge(paths)
    if vulture.exit_code == ExitCode.InvalidInput:
        raise SystemExit("Vulture could not scan all inputs")
    findings = [
        dict(tool="vulture", file=item.filename.relative_to(ROOT).as_posix(), start=item.first_lineno,
             end=item.last_lineno, rule=item.typ, message=item.message, confidence=item.confidence)
        for item in vulture.get_unused_code(min_confidence=60)
    ]
    result = subprocess.run(
        [local_tool("ruff"), "check", "--isolated", "--no-cache", "--ignore-noqa",
         "--select", "F401,F841,F842", "--output-format=json", "--exit-zero", *paths],
        capture_output=True, text=True, encoding="utf-8", check=True,
    )
    findings.extend(
        dict(tool="ruff", file=Path(row["filename"]).relative_to(ROOT).as_posix(),
             start=row["location"]["row"], end=row["end_location"]["row"],
             rule=row["code"], message=row["message"])
        for row in json.loads(result.stdout)
    )
    allowlist = json.loads(Path(__file__).with_name("dead_code_allowlist.json").read_text(encoding="utf-8"))
    allowed = {(row["tool"], row["file"], row["rule"], message): row["reason"]
               for row in allowlist for message in row["messages"]}
    kept, suppressed = [], []
    for row in sorted(findings, key=lambda row: (row["file"], row["start"], row["tool"])):
        key = (row["tool"], row["file"], row["rule"], row["message"])
        if key in allowed:
            suppressed.append(dict(row, reason=allowed[key]))
        else:
            kept.append(row)
    save_json(REPORTS / "python.json", dict(files_scanned=len(paths), findings=kept, suppressed=suppressed))


if __name__ == "__main__":
    main()
