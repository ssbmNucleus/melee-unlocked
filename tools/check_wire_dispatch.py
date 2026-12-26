#!/usr/bin/env python3
"""Handler coverage for schema opcodes across the host variants.

The Slippi host and a peer-to-peer session share the private switch in
source_host.cpp. The Linux host answers no command. An opcode that the
schema names must appear in a host handler, and every opcode command must
say what an unknown byte does: empty (success, no payload), reject (the
handler or the size check refuses it), or fallback (another host answers).
"""
# SPDX-License-Identifier: GPL-2.0-or-later

import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = ROOT / "port/runtime/abi/mu_wire.toml"
SWITCH = ROOT / "port/app/source_host.cpp"
LINUX = ROOT / "port/linux/host_services.cpp"
POLICIES = {"empty", "reject", "fallback"}
SKIP_NAMES = {".gen.h"}


def host_text(directories):
    chunks = []
    for directory in directories:
        for path in sorted(directory.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in {".c", ".h", ".cpp", ".hpp", ".inc"}:
                continue
            if any(path.name.endswith(suffix) for suffix in SKIP_NAMES):
                continue
            chunks.append(path.read_text(encoding="utf-8", errors="replace"))
    return "\n".join(chunks)


def main():
    directories = [Path(arg) for arg in sys.argv[1:]] or [
        ROOT / "port/app", ROOT / "port/runtime", ROOT / "port/mods", ROOT / "port/linux"]
    schema = tomllib.loads(SCHEMA.read_text(encoding="utf-8"))
    text = host_text(directories)
    errors = []
    covered = 0
    for command, table in schema.get("command", {}).items():
        ops = table.get("ops")
        if not ops:
            continue
        policy = table.get("unknown")
        if policy not in POLICIES:
            errors.append(f"{command}: unknown must be empty, reject, or fallback")
        short = table["name"].upper()
        for name in ops:
            token = f"MUW_{short}_OP_{name.upper()}"
            covered += 1
            if token not in text:
                errors.append(f"{command}: {token} has no host handler")
    switch = SWITCH.read_text(encoding="utf-8")
    if "switch (c)" not in switch:
        errors.append("source_host.cpp: private dispatch is not a switch on the command byte")
    for alias in ("case MU_CMD_ONLINE_OPTION:", "case MU_CMD_REPLAY_GATE:"):
        if alias in switch:
            errors.append(f"source_host.cpp: {alias} duplicates its shared command byte")
    linux = LINUX.read_text(encoding="utf-8")
    stub = linux.split("int32_t h_slippi(", 1)
    if len(stub) != 2 or "return -1;" not in stub[1].split("}", 1)[0]:
        errors.append("linux host: h_slippi must stay unanswered (return -1)")
    if errors:
        print("\n".join(errors))
        return 1
    print(f"wire dispatch: {covered} opcodes covered; slippi and p2p share the private switch; linux answers none")
    return 0


if __name__ == "__main__":
    sys.exit(main())
