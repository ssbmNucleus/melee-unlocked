"""Runs two port instances through an online match and reports their time sync.

Uses direct local peering. --user-a and --user-b can select user folders within the run.

    python tools/online_pair.py [--frames 3600] [--script port/scripts/online_unranked.txt] [--base-port 41100]

Four players (Teams) and mixed engines per slot: tools/online_quad.py.
"""
import argparse
import os
import re
import sys
import time
from contextlib import ExitStack
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from agent_launch import launch_agent, run_path
from melee_iso import require_iso

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / "build-host/port/Release/melee_source.exe"


def parse(path):
    frames, sync = {}, []
    for line in open(path, errors="replace"):
        m = re.search(r"online frame (\d+) wall ([\d.]+) s retrace (\d+)", line)
        if m:
            frames[int(m.group(1))] = (float(m.group(2)), int(m.group(3)))
        m = re.search(r"(halting|advancing) on frame (\d+) .*offset (-?\d+) us, (\d+) frames", line)
        if m:
            sync.append((int(m.group(2)), m.group(1)[:3], int(m.group(3)), int(m.group(4))))
    return frames, sync


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames", type=int, default=3600)
    ap.add_argument("--script", default="port/scripts/online_unranked.txt")
    ap.add_argument("--out", default="reports/native-validation")
    ap.add_argument("--real", action="store_true", help="legacy option, unavailable with the agent account lock")
    ap.add_argument("--user-a")
    ap.add_argument("--user-b")
    ap.add_argument("--only", choices=["A", "B"], help="launch a single instance (the other side is external)")
    ap.add_argument("--iso")
    ap.add_argument("--exe", type=Path, default=EXE)
    ap.add_argument("--base-port", type=int, default=41100, help="A listens on base, B on base+1")
    ap.add_argument("--extra", nargs=argparse.REMAINDER, default=[])
    args = ap.parse_args()
    if args.real:
        ap.error("--real requires a player session; this runner uses the agent account lock")
    iso = require_iso(args.iso, install=args.exe.parent).resolve()
    out = ROOT / args.out
    env = dict(os.environ, MELEE_NO_GC_ADAPTER="1")
    runs = {}
    base = args.base_port
    try:
        with ExitStack() as stack:
            for name, idx, port, other in (("A", 0, base, base + 1), ("B", 1, base + 1, base)):
                if args.only and args.only != name:
                    continue
                d = run_path(out, f"peer{name}")
                user = args.user_a if name == "A" else args.user_b
                extra = ["--frames", str(args.frames), "--script", str(ROOT / args.script), "--replay-dir", str(d),
                         "--time-base", "1", "--local-peer", f"{idx}:{port}:127.0.0.1:{other}", *args.extra]
                run = stack.enter_context(launch_agent(args.exe, iso, d, timeout=args.frames / 40 + 60,
                                                       user_dir=user, cwd=ROOT, env=env, extra=extra))
                runs[name] = run
                print(name, "started, PID", run.process.pid)
                time.sleep(2)
            for name, run in runs.items():
                status = run.wait()
                print(name, "exit", status, "(timed out)" if run.timed_out else "")
    except (OSError, ValueError) as error:
        ap.exit(2, f"online pair: {error}\n")
    frames_by_peer = {}
    for name, run in runs.items():
        frames, sync = parse(run.run_dir / "log.txt")
        frames_by_peer[name] = frames
        print(f"== {name}: {len(frames)} online frame stamps, {len(sync)} sync events")
        for s in sync[:40]:
            print("  ", s)
    if len(runs) == 2:
        A, B = frames_by_peer["A"], frames_by_peer["B"]
        print("frame   A-B wall ms   A retrace-frame   B retrace-frame")
        for f in sorted(set(A) & set(B)):
            if f % 60 == 0:
                print(f"{f:5d}   {1000 * (A[f][0] - B[f][0]):9.1f}   {A[f][1] - f:8d}   {B[f][1] - f:8d}")
    return int(any(run.timed_out for run in runs.values()))


if __name__ == "__main__":
    sys.exit(main())
