#!/usr/bin/env python3
# Costumes the structure check accepts, loaded and drawn by the game itself.
# SPDX-License-Identifier: GPL-2.0-or-later
"""The structure check's (port/runtime/host/model_check.h) accepted inputs, in the game.

port_model_check_fuzz_test changes valid costume files and keeps some of those the check accepts and
the peer rule serves (--keep). This script has the game load each one: a hidden offline match in which
port 1's fighter is handed the file through the test hook MELEE_TEST_PORT_SKIN (the same path an
opponent's skin takes: the served form, then the game's archive check and its model loaders), played
for a few hundred frames so that the fighter is loaded, animated and drawn.

    python tools/model_check_game_load.py --exe build-host/port/Release/melee_source.exe \
        --fuzz build-host/port/Release/port_model_check_fuzz_test.exe --iso <disc> --out <scratch folder> \
        [--count 24] [--seed 7] [--jobs 2]

A file passes when the game ends by itself with exit code 0, wrote no crash report, and its log says
the port wore the file. Prints one line per file and the totals; exit 1 when a file did not pass.
The match is the one port/tests/match_digest_test.py plays (--match 31:11:13: port 1 is Ness in
his default costume, PlNsNr.dat). Nothing here reaches a network: MELEE_AGENT_COPY=1.
"""
import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SLOT = "PlNsNr.dat"     # what port 1 loads in --match 31:11:13
MATCH = "31:11:13"
FRAMES = 2300           # the match starts near retrace 1527
LIMIT = 300.0
CRASH_FILES = ("melee_port_crash.txt", "melee_port_crash.dmp")


def start(exe, iso, dll, scratch, skin):
    scratch.mkdir(parents=True, exist_ok=True)
    (scratch / "settings.ini").write_text("discordon 0\n", encoding="ascii")
    env = {k: v for k, v in os.environ.items() if not k.startswith("MELEE_TEST_")}
    env["MELEE_GAME_DLL"] = str(dll)
    env["MELEE_NO_GC_ADAPTER"] = "1"
    env["MELEE_AGENT_COPY"] = "1"
    if skin:
        env["MELEE_TEST_PORT_SKIN"] = f"0:{skin}"
    args = [str(exe), "--hidden", "--no-dialogs", "--volume", "0", "--no-music", "--iso", str(iso),
            "--settings-path", str(scratch / "settings.ini"), "--sys-dir", str(ROOT / "port" / "slippi_sys"),
            "--sysgen-data-dir", str(scratch / "sysgen"), "--user-dir", str(scratch / "User" / "Slippi"),
            "--card-dir", str(scratch / "Card"), "--replay-dir", str(scratch / "Replays"),
            "--fighters-dir", "none", "--log-file", str(scratch / "port.log"),
            "--fast", "--time-base", "0", "--rng-seed", "0x12345678", "--frames", str(FRAMES),
            "--script", str(ROOT / "port" / "tests" / "fixtures" / "digest_vs.txt"), "--match", MATCH]
    flags = 0x00004000 if os.name == "nt" else 0   # below normal priority
    # The crash report goes to the working directory: one of its own per run.
    return subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            cwd=str(scratch), env=env, creationflags=flags)


def verdict(scratch, code):
    log = scratch / "port.log"
    text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
    if code is None:
        return False, f"still running after {LIMIT:.0f} s (ended)"
    if any((scratch / name).is_file() for name in CRASH_FILES):
        return False, "wrote a crash report"
    if code != 0:
        return False, f"exit {code if code < 256 else hex(code & 0xFFFFFFFF)}"
    if f"port 0 wears its own {SLOT}" not in text:
        refused = [line for line in text.splitlines() if "opponent skins: port 0" in line]
        return False, "the port did not wear the file" + (": " + refused[-1][-160:] if refused else "")
    return True, "loaded, played and ended"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--fuzz", required=True)
    ap.add_argument("--iso", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--dll")
    ap.add_argument("--count", type=int, default=24)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--jobs", type=int, default=2, choices=(1, 2))
    args = ap.parse_args()
    exe = Path(args.exe).resolve()
    dll = Path(args.dll).resolve() if args.dll else exe.parent / ("melee_game.dll" if os.name == "nt" else "melee_game.so")
    out = Path(args.out).resolve()
    kept = out / "kept"
    kept.mkdir(parents=True, exist_ok=True)
    if not dll.is_file():
        raise SystemExit(f"no game library at {dll}")
    made = subprocess.run([str(Path(args.fuzz).resolve()), "--iso", args.iso, "--seconds", "45", "--seed", str(args.seed),
                           "--keep", str(kept), str(args.count), "--keep-slot", SLOT],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(made.stdout.strip().splitlines()[-1] if made.stdout.strip() else "")
    if made.returncode != 0:
        print(made.stdout)
        raise SystemExit("the changed-input test itself failed")
    files = sorted(kept.glob("*.dat"))[:args.count]
    if not files:
        raise SystemExit("no accepted costume was kept")
    # The file as it is on the disc first: the run the others are held against.
    queue = [None] + files
    passed = failed = 0
    running = []
    began = time.monotonic()

    def finish(entry):
        nonlocal passed, failed
        skin, proc, scratch, t0 = entry
        try:
            code = proc.wait(timeout=max(1.0, LIMIT - (time.monotonic() - t0)))
        except subprocess.TimeoutExpired:
            proc.kill()   # this script's own child, by its handle
            proc.wait()
            code = None
        if skin is None:
            ok = code == 0 and not any((scratch / name).is_file() for name in CRASH_FILES)
            note = "the disc's own costume: " + ("played and ended" if ok else f"exit {code}")
        else:
            ok, note = verdict(scratch, code)
        passed += ok
        failed += not ok
        print(f"{'pass' if ok else 'FAIL'}  {skin.name if skin else '(no file)':<22} {note}", flush=True)

    for index, skin in enumerate(queue):
        while len(running) >= args.jobs:
            finish(running.pop(0))
        scratch = out / "runs" / (f"{index:03d}")
        running.append((skin, start(exe, args.iso, dll, scratch, str(skin) if skin else None), scratch, time.monotonic()))
    while running:
        finish(running.pop(0))
    print(f"{passed + failed} runs in {time.monotonic() - began:.0f} s: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
