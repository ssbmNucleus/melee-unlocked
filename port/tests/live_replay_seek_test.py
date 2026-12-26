"""Seek and retry in frames appended after the replay viewer opened the file."""
# SPDX-License-Identifier: GPL-2.0-or-later
import gzip
import os
from pathlib import Path
import re
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent  # noqa: E402
from game_launch import require_disc
from run_tests import shared_sysgen_dir  # noqa: E402
FIXTURE = ROOT / "port/tests/fixtures/te-no-screen-rumble.slp.gz"


def chunks():
    data = gzip.decompress(FIXTURE.read_bytes())
    end = 15 + int.from_bytes(data[11:15], "big")
    table_end = 16 + data[16]
    sizes = {data[i]: int.from_bytes(data[i + 1:i + 3], "big") for i in range(17, table_end, 3)}
    cut = {}
    pos = table_end
    while pos < end:
        command = data[pos]
        next_event = pos + 1 + sizes[command]
        if command in (0x3A, 0x3C):
            frame = int.from_bytes(data[pos + 1:pos + 5], "big", signed=True)
            cut[command, frame] = next_event
        pos = next_event
    first = cut[0x3C, 180]
    second = cut[0x3A, 601]  # 601 has just started; only frames through 600 are playable.
    return data[:11] + bytes(4) + data[15:first], data[first:second], data[second:end]


def wait_log(process, log, pattern):
    deadline = time.monotonic() + 25 * COVERAGE_TIMEOUT_FACTOR
    text = ""
    while time.monotonic() < deadline:
        if log.exists():
            text = log.read_text(errors="replace")
            match = re.search(pattern, text)
            if match:
                return match
        if process.poll() is not None:
            break
        time.sleep(0.05)
    raise AssertionError(f"Missing {pattern!r} (exit {process.poll()}):\n{text[-2500:]}")


def check(exe, iso, dll, out):
    out.mkdir(parents=True, exist_ok=True)
    replay, log = out / "growing.slp", out / "port.log"
    initial, growth, rest = chunks()
    env = {key: value for key, value in os.environ.items() if not key.startswith("MELEE_TEST_")}
    env.update(MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1", MELEE_GAME_DLL=str(dll),
               MELEE_TEST_REPLAY_CONTROLS="seek@181:900", MELEE_TEST_TAKEOVER="650,0,700")
    sysgen = shared_sysgen_dir(out / "sysgen")
    extra = ["--headless", "--fast", "--frames", "3000", "--replay", str(replay),
             "--sysgen-data-dir", str(sysgen),
             "--replay-dir", str(out / "replays"), "--sys-dir", str(ROOT / "port/slippi_sys")]
    with replay.open("wb") as writer:
        writer.write(initial)
        writer.flush()
        with launch_agent(exe, iso, out, timeout=90, cwd=out, env=env, extra=extra) as game:
            process = game.process
            wait_log(process, log, r"replay: waiting for frame 181 of .+ \(read to frame 180,")
            writer.write(growth)
            writer.flush()
            landed = wait_log(process, log, r"replay: jumped to frame (-?\d+) \(from 181,")
            assert landed[1] == "600", f"Expected last playable frame 600, landed at {landed[1]}"
            writer.write(rest)
            writer.flush()
            wait_log(process, log, r"replay: takeover of P1 from frame 650")
            wait_log(process, log, r"replay: jumped to frame 650 \(from 700,")
            writer.close()
            assert process.wait(timeout=25 * COVERAGE_TIMEOUT_FACTOR) == 0, "Live replay viewer did not exit cleanly"
            assert game.wait() == 0 and not game.timed_out, "Live replay viewer did not exit cleanly"
    print("PASS: opened through 180, sought to final frame 600, and retried from 700 back to 650")


if __name__ == "__main__":
    found = require_disc(sys.argv[1])
    if not found:
        sys.exit(77)
    exe, iso, dll = map(Path, found)
    if len(sys.argv) > 2:
        check(exe, iso.resolve(), dll, Path(sys.argv[2]).resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="mu_live_replay_seek_") as temp:
            check(exe, iso.resolve(), dll, Path(temp))
