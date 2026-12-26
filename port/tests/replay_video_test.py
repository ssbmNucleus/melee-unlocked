"""Focused D3D12 replay-export test. Run with a complete fixture and a disposable output folder."""
import argparse
import csv
import hashlib
import json
from math import ceil
import os
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from agent_launch import launch_agent


def schedule_output(folder, times, width, height, fps):
    sidecar = (folder / "frames.json").read_bytes()
    description = json.loads(sidecar)
    assert (description["width"], description["height"], description["fps"]) == (width, height, fps)
    rows = description["frames"]
    files = sorted(folder.glob("frame_*.png"))
    assert len(rows) == len(times) == len(files), (len(rows), len(times), len(files))
    assert not (folder / ".recording").exists()
    hashes = []
    for i, (sample, requested, path) in enumerate(zip(rows, times, files)):
        assert path.name == f"frame_{i:06d}.png", path
        with path.open("rb") as image:
            assert image.read(16) == b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR"
            assert struct.unpack(">II", image.read(8)) == (width, height), path
            image.seek(0)
            hashes.append(hashlib.file_digest(image, "sha256").hexdigest())
        frame = ceil(requested)
        # At a hard cut the renderer may draw the exact right endpoint.
        assert sample["replay_frame"] == frame, (requested, sample)
        phase = 1 + requested - frame
        assert abs(sample["phase"] - phase) < 1e-10 or sample["phase"] == 1, (requested, sample)
    return sidecar, hashes


def run(args, name, extra, replay=None, expect=0, capture_at=None):
    out = args.out / name
    out.mkdir(parents=True)
    (out / "settings.ini").write_text("discordon 0\nvsync 0\nclean_replays 1\n", encoding="ascii")
    user = out / "user"
    user.mkdir()
    (user / "user.json").write_text(
        json.dumps({"uid": "video-fixture", "playKey": "fixture", "displayName": "Replay fixture",
                    "connectCode": "TEST#107"}), encoding="ascii")
    env = {k: v for k, v in os.environ.items() if not k.startswith("MELEE_TEST_")}
    env.pop("MU_AGENT_TEST_BACKEND", None)
    env.update(MELEE_NO_GC_ADAPTER="1",
               MELEE_TEST_MOD_BROWSER_API="http://127.0.0.1:1/api/public/v1",
               MELEE_TEST_LOBBY_API="http://127.0.0.1:1", MELEE_TEST_MM_HOST="127.0.0.1:1")
    if capture_at is not None:
        env["MELEE_TEST_CAPTURE_MATCH_FRAME"] = str(capture_at)
    common = ["--no-remember-iso", "--fighters-dir", "none", "--replay-dir", str(out / "Replays"),
              "--sysgen-data-dir", str(args.sysgen), "--shader-cache", str(args.shaders), "--backend", "d3d12",
              "--load-settings", "--aspect", "4:3", "--scale", "1", "--window", "960x720",
              "--replay", str(replay or args.replay)]
    started = time.monotonic()
    with launch_agent(args.exe, args.iso, out, timeout=240, sys_dir=args.sys_dir,
                      extra=[*common, *extra(out)], env=env, use_shared_caches=False) as client:
        code = client.wait()
        elapsed = time.monotonic() - started
        print(f"{name}: exit={code}, wall={elapsed:.2f}s", flush=True)
        if code != expect or client.timed_out:
            log = client.log_path.read_text(errors="replace") if client.log_path.exists() else ""
            raise AssertionError(f"{name}: expected {expect}, saw {code}\n{log[-6000:]}")
    return out, elapsed


def record(args, name, times, size=None, replay=None, expect=0):
    def flags(out):
        schedule = out / "schedule.txt"
        schedule.write_text("".join(f"{value:.10f}\n" for value in times), encoding="ascii")
        values = ["--record-video", str(out / "video"), "--record-fps", "60", "--record-schedule", str(schedule)]
        if size:
            values += ["--record-size", f"{size[0]}x{size[1]}"]
        return values
    out, elapsed = run(args, name, flags, replay=replay, expect=expect)
    folder = out / "video"
    if expect:
        assert not folder.exists(), folder
        return
    description, hashes = schedule_output(folder, times, *(size or (960, 720)), 60)
    byte_count = sum(p.stat().st_size for p in folder.glob("*.png"))
    print(f"{name}: {len(times) / elapsed:.2f} output fps, {byte_count} PNG bytes", flush=True)
    return description, hashes


def check_range(args, name, first, last, *, slow=False):
    def flags(out):
        return ["--replay-start", str(first), "--replay-end", str(last),
                "--frame-times", str(out / "presented.csv"),
                *(["--replay-speed", "0.2", "--frame-mode", "authored-interpolate", "--fps", "120"] if slow else [])]
    out, _ = run(args, name, flags)
    with (out / "presented.csv").open(newline="") as trace:
        rows = [r for r in csv.DictReader(trace)
                if (r["source_scene_major"], r["source_scene_minor"]) == ("14", "1")]
    match = [int(r["source_replay_frame"]) for r in rows]
    if slow:
        assert match == sorted(match)
        match = list(dict.fromkeys(match))
    assert match == list(range(first, last + 1)), match
    assert float(rows[0]["phase"]) == float(rows[-1]["phase"]) == 1.0
    print(f"{name}: exact presented Slippi frames {match[0]}..{match[-1]}", flush=True)


def capture(args, name, match_frame, count, pinned=False):
    def flags(out):
        phase = ["--frame-mode", "authored-interpolate", "--fps", "120", "--pin-phase", "1"] if pinned else []
        return ["--threaded-renderer", *phase, "--frame-times", str(out / "presented.csv"),
                "--capture", str(out / "cap.ppm"), "--capture-burst", str(count)]
    run(args, name, flags, capture_at=match_frame)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("exe", "iso", "sys-dir", "replay", "out", "shaders", "sysgen"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--refused", type=Path)
    parser.add_argument("--first", type=int, default=60)
    parser.add_argument("--last", type=int, default=75)
    parser.add_argument("--capture-at", type=int, default=59)
    parser.add_argument("--pilot", action="store_true")
    parser.add_argument("--recordings-only", action="store_true")
    args = parser.parse_args()
    if args.pilot:
        check_range(args, "first-frame", -123, -123)
        check_range(args, "middle-range", args.first, args.last)
        check_range(args, "slow-range", args.first, args.last, slow=True)
        times = [-123, args.first, args.first + 0.2, args.last, args.first + 0.2]
        _, hashes = record(args, "irregular", times, size=(320, 240))
        assert hashes[2] == hashes[4] and hashes[1] != hashes[2], hashes
        if args.refused:
            record(args, "refused", [-123], replay=args.refused, expect=5)
        return
    slow = [n / 5 for n in range(args.first * 5, args.last * 5 + 1)]
    normal = list(range(args.first, args.last + 1))
    reference = []
    for i in range(1, 4):
        result = (record(args, f"slow-{i}", slow), record(args, f"normal-{i}", normal))
        if reference:
            assert result == reference, "Re-recording produced different images or sidecar bytes"
        reference = result
    print("Both schedules reproduced byte-identical PNGs and sidecars on three runs each", flush=True)
    if not args.recordings_only:
        count = len(normal) + 4
        capture(args, "pinned", args.capture_at, count, pinned=True)
        capture(args, "playback", args.capture_at, count)


if __name__ == "__main__":
    main()
