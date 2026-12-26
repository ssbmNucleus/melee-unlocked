"""Check the installed look that reaches Battlefield's actual match preload."""
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from agent_launch import launch_agent
from game_launch import disc_path
from companion_texture_diagnostic import read_disc_file


def check(exe, iso, root, output):
    filename = "GrNBa.dat"
    retail = read_disc_file(iso, filename)
    skin = bytearray(retail)
    # Tag an unused byte in the DAT header without changing the stage's data.
    assert skin[31] == 0
    skin[31] = 1
    asset = root / filename
    asset.write_bytes(skin)

    env = dict(os.environ, MELEE_TEST_TRACE_ARCHIVES="/grnba.dat", MELEE_NO_GC_ADAPTER="1")
    with launch_agent(exe, iso, root, timeout=40, extra=("--import-cosmetic", str(asset)), env=env) as run:
        assert run.wait() == 0, (root / "log.txt").read_text(errors="replace")

    profile = root / "CosmeticMods/state.json"
    state = json.loads(profile.read_text(encoding="utf-8"))
    # One eligible look makes the pool deterministic while exercising match publication.
    state["profile"]["enabled"] = True
    state["profile"]["stage_pool_vanilla_off"] = [filename]
    profile.write_text(json.dumps(state), encoding="utf-8")
    script = root / "pads.txt"
    script.write_text("0\n", encoding="ascii")
    digest = root / "digest.csv"
    extra = ("--headless", "--fast", "--boot-match", "--match", "31:11:13", "--script", str(script),
             "--frames", "140", "--time-base", "0", "--rng-seed", "0x12345678", "--state-digest", str(digest))
    with launch_agent(exe, iso, root, timeout=60, extra=extra, env=env) as run:
        assert run.wait() == 0, run.log_path.read_text(errors="replace")[-4000:]
        log = run.log_path.read_text(encoding="utf-8", errors="replace")

    assert "cosmetics: match " in log, log[-4000:]
    pieces = {}
    for entry, start, length in re.findall(r"archive trace: lookup /grnba\.dat (\d+) (\w+) (\d+)", log):
        start = int(start, 16)
        if start < 0x80000000:
            continue
        assert int(length) == len(skin), (entry, start, length)
        for address, size, digest_hex in re.findall(rf"archive trace: copy {entry} (\w+) (\d+) (\w+)", log):
            offset, size = int(address, 16) - start, int(size)
            assert digest_hex == sha256(skin[offset:offset + size].ljust(size, b"\0")).hexdigest()
            pieces[offset] = (size, digest_hex)
    covered = 0
    for offset, (size, _) in sorted(pieces.items()):
        assert offset <= covered
        covered = max(covered, offset + size)
    assert covered >= len(skin), "the match did not read the installed stage archive"
    frames = digest.read_bytes()
    assert frames.count(b"\n") > 100, "the match did not advance"
    trace = {"archive": sha256(skin).hexdigest(), "reads": sorted(pieces.items()),
             "frames": sha256(frames).hexdigest()}
    print(json.dumps(trace, sort_keys=True))
    if output:
        output.mkdir(parents=True, exist_ok=True)
        (output / "stage-skin.json").write_bytes((json.dumps(trace, sort_keys=True) + "\n").encode())
        (output / "stage-skin.csv").write_bytes(frames)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    iso = disc_path()
    if iso is None:
        return 77
    with tempfile.TemporaryDirectory(prefix="mu_stage_look_") as scratch:
        check(args.exe.resolve(), iso.resolve(), Path(scratch), args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
