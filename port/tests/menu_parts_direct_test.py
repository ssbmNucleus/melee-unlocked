"""Different local menu parts and a Default pair play rollback Direct on loopback."""
# SPDX-License-Identifier: GPL-2.0-or-later
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from menu_archive_behavior_test import BROWSE, CONNECT, MENU_BASE, MENU_END, TRACE, pads, settings, variants
from new_stage_behavior_test import CSS as SELECT_FIGHTERS
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent
from companion_texture_diagnostic import read_disc_file
from digest_compare import read_trace_log
from game_launch import OFFLINE_STUBS, fresh_env, port_base, require_disc
from online_quad import ROOT, direct_games_done, main as run_pair


CSS, SSS, MAIN = ("MnSlChr.usd", "MnSlMap.usd", "MnMaAll.usd")
NAMES = {"doors": "Doors", "icons": "Icons", "css-bg": "Background",
         "sss-bg": "Stage Select Background", "main": "Main Menu"}
FRAMES = 3600
EXTRACT_TIMEOUT = 15 * COVERAGE_TIMEOUT_FACTOR


def patch_texture(data, desc, expected, at, patch):
    assert struct.unpack_from(">IHHI", data, 32 + desc) == expected
    return data[:32 + at] + patch + data[32 + at + len(patch):]


def prepare(root, iso, extractor):
    stock = {name: read_disc_file(iso, name) for name in (CSS, SSS, MAIN)}
    dark_doors, _, _ = variants(stock[CSS])
    # Retint the first fighter tile's RGB5A3 palette in the same post as the doors.
    door_icons = patch_texture(dark_doors, 0x34f224, (0x17fe0, 64, 56, 9),
                               0x18de0, b"\x83\xff" * 256)
    # Separate CSS post: change the background fog from blue to amber.
    clean_css = stock[CSS]
    assert clean_css[32 + 0x5120:36 + 0x5120] == b"\x00\x00\x66\xff"
    amber_css = clean_css[:32 + 0x5120] + b"\x92\x43\x00\xff" + clean_css[36 + 0x5120:]
    stage = patch_texture(stock[SSS], 0x6d1bc, (0x2860, 320, 240, 8),
                          0xbe60, b"\xfc\x17" * 16)
    main = patch_texture(stock[MAIN], 0x4178, (0x8b40, 64, 64, 1),
                         0x8b40, bytes(64 * 64))
    posts = (
        (CSS, door_icons, ("doors", "icons")),
        (CSS, amber_css, ("css-bg",)),
        (SSS, stage, ("sss-bg",)),
        (MAIN, main, ("main",)),
        (CSS, clean_css[:32 + 0x5120] + b"\x21\x71\x99\xff" + clean_css[36 + 0x5120:], ("css-bg",)),
    )
    for number, (target, post, kinds) in enumerate(posts, 101):
        folder = root / f"post-{number}"
        folder.mkdir()
        retail, custom = folder / "retail", folder / "post"
        retail.write_bytes(stock[target])
        custom.write_bytes(post)
        subprocess.run([str(extractor), target, str(retail), str(custom), str(folder)], check=True, timeout=EXTRACT_TIMEOUT)
        assert {p.name for p in folder.iterdir()} == {"retail", "post", *kinds}, folder
        yield number, target, {kind: (folder / kind).read_bytes() for kind in kinds}


def install(player, posts):
    store = player / "MenuMods"
    store.mkdir()
    records = []
    for number, target, parts in posts:
        for kind, data in parts.items():
            key = f"{kind}-m{number}"
            digest = sha256(data).hexdigest()
            (store / f"{key}-{digest}.part").write_bytes(data)
            records.append(dict(id=key, part=kind, target=target, file_id=number, mod_id=number + 100,
                                name=f"Menu post {number}", size=len(data), sha256=digest))
    (store / "installed.json").write_text(json.dumps({"mods": records}), encoding="ascii")


def archive_read(log, name, custom, expected=None):
    path = "/" + name.lower()
    lookups = re.findall(re.escape(TRACE + f"lookup {path} ") + r"(\d+) ([\dA-F]+) (\d+)", log)
    assert lookups, f"no archive lookup for {path}"
    digests = set()
    for entry, start_hex, length in set(lookups):
        start = int(start_hex, 16)
        assert (MENU_BASE <= start < MENU_END) == custom, (path, start_hex)
        copied = {int(offset, 16) - start: (int(size), digest)
                  for offset, size, digest in re.findall(re.escape(TRACE + f"copy {entry} ") +
                                                        r"([\dA-F]+) (\d+) ([\da-f]{64})", log)}
        cursor = 0
        signature = sha256()
        for offset, (size, digest) in sorted(copied.items()):
            assert offset == cursor, (path, cursor, offset)
            if expected is not None:
                assert digest == sha256(expected[offset:offset + size]).hexdigest(), (path, offset, size)
            cursor += size
            signature.update(bytes.fromhex(digest))
        assert cursor == int(length), (path, cursor, length)
        if expected is not None:
            assert cursor == len(expected), (path, cursor, len(expected))
        digests.add(signature.hexdigest())
    assert len(digests) == 1, (path, digests)
    return digests.pop()


def check_clean_profile(exe, iso, dll, root, extractor):
    profile = root / "clean"
    profile.mkdir()
    script = profile / "pad.txt"
    # Open the Menus Gallery, then visit the ordinary VS character and stage select screens.
    choices = BROWSE + [(1100, "B"), (1200, "B"), (1300, "B"), (1400, "DU"), (1500, "A"), (1600, "A")]
    css = re.sub(r"^\d+", lambda m: str(int(m[0]) + 1050), SELECT_FIGHTERS, flags=re.M)
    script.write_text(pads(choices) + css, encoding="ascii")
    assert not (profile / "settings.ini").exists() and not (profile / "MenuMods").exists()
    env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "SLIPPI_", MELEE_GAME_DLL=str(dll.resolve()),
                    MELEE_NO_GC_ADAPTER="1", MELEE_TEST_TIME_SCALE="3",
                    MELEE_TEST_TRACE_ARCHIVES="/mnmaall.usd,/mnslchr.usd,/mnslmap.usd", **OFFLINE_STUBS)
    args = ["--load-settings", "--headless", "--script", str(script), "--card-dir", str(profile / "card"),
            "--replay-dir", str(profile / "replays"), "--fighters-dir", "none", "--frames", "2100",
            "--time-base", "1", "--rng-seed", "1"]
    with launch_agent(exe, iso, profile, timeout=90, env=env, sys_dir=ROOT / "port/slippi_sys", extra=args) as game:
        assert game.wait() == 0 and not game.timed_out, game.log_path
    log = (profile / "port.log").read_text(errors="replace")
    events = [line for line in log.splitlines() if "scene: major" in line or "mods menu:" in line]
    print("\n".join(events[-20:]), flush=True)
    assert "mods menu: Browse, Menus" in log and "Menus on; Fighters coming soon" in log
    assert "menu mods: applied" not in log and "slippi menus: on" in log
    for name, post in ((CSS, 101), (SSS, 103), (MAIN, 104)):
        retail = root / f"post-{post}" / "retail"
        reference = retail
        if name != CSS:
            reference = profile / name
            diff = ROOT / "port/slippi_sys/GameFiles/GALE01" / (name + ".diff")
            subprocess.run([str(extractor), "--patch", str(retail), str(diff), str(reference)],
                           check=True, timeout=EXTRACT_TIMEOUT)
        data = reference.read_bytes()
        archive_read(log, name, False, data)
        print(f"Fresh profile {name}: all {len(data)} bytes matched, SHA-256 {sha256(data).hexdigest()}", flush=True)


def game_results(log, path):
    sections = log.split("slippi: online game starts")
    assert len(sections) == 3, path
    results, rollbacks = [], 0
    for section in sections[1:]:
        assert "rollback load failed" not in section and "DESYNC" not in section, path
        end, = re.findall(r"online: match over at frame (\d+)", section)
        checked = re.findall(r"checksums agree through frame \d+ \(([1-9]\d*) compared, 0 mismatched\)", section)
        rolled_back, = re.findall(r"online game summary: [^\r\n]+?, (\d+) rollbacks,", section)
        rollbacks += int(rolled_back)
        assert checked, (path, end, "no compared checksums")
        states = read_trace_log(path, section)
        end = int(end)
        assert end in states, (path, end, max(states))
        results.append((end, states[end]))
        print(f"{path.parent.name}: frame {end}, {checked[-1]} compared, {rolled_back} rollbacks, "
              f"final state {states[end]['sum']} / seed {states[end]['seed']}")
    setup_hashes = re.findall(r"setup hash ([a-f0-9]{16}): every peer that checks agrees", log)
    assert len(setup_hashes) == len(results), (path, setup_hashes)
    return (setup_hashes, results), rollbacks


def check_pair(exe, iso, dll, pair, posts):
    env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "MELEE_NET_", "QUAD_SLOT", "SLIPPI_",
                    MELEE_GAME_DLL=str(dll.resolve()), MELEE_ONLINE_TEST_TIMER="8", MELEE_ONLINE_TEST_STOCKS="1",
                    MELEE_TEST_TRACE_ARCHIVES="/mnmaall.usd,/mnslchr.usd,/mnslmap.usd",
                    MELEE_TRACE_P2P_PADS="1", MELEE_EARLY_INPUTS="0", **OFFLINE_STUBS)
    scripts = []
    # B (port 1) walks off Final Destination in game one, so B picks the
    # rematch stage through the real online stage-select screen.
    for slot, fighter in enumerate((2, 9)):
        player = pair / f"p{slot + 1}"
        settings(player)
        if posts[slot]:
            install(player, posts[slot])
        script = player / "pad.txt"
        walk_off = "825 sx=127\n1020\n" if slot == 0 else ""
        steps = ([(1420, "A"), (1520, "START"), (1960, "START")] if slot == 0 else
                 [(850, "A"), (935, "X"), (1420, "A"), (2220, "START")])
        actions = pads([(t, "X" if slot else "A") for t in range(2360, 2641, 40)])
        script.write_text(CONNECT.removesuffix("@matchrt\n0\n") + walk_off + pads(steps) + actions, encoding="ascii")
        scripts.append(str(script))
        env[f"QUAD_SLOT{slot}_CWD"] = str(player)
        env[f"QUAD_SLOT{slot}_ENV"] = f"MELEE_TEST_CSS_CHAR={fighter}"
        env[f"QUAD_SLOT{slot}_EXTRA"] = "--load-settings --card-dir card"
    args = ["--slippi-direct", "--engines", str(exe), "--scripts", ",".join(scripts), "--iso", str(iso),
            "--frames", str(FRAMES), "--out", str(pair), "--base-port", str(port_base(40)),
            "--lag-ms", "65", "--stagger", "0.15", "--timeout", "135", "--extra",
            "--fighters-dir", "none", "--sys-dir", str(ROOT / "port/slippi_sys"),
            "--online-delay", "2", "--test-stage", "32"]
    status = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 2, replays=True))
    if status:
        for path in pair.glob("p*/port.log"):
            events = [line for line in path.read_text(errors="replace").splitlines()
                      if re.search(r"scene: major|match over|FATAL|game crash", line)]
            print(f"{path.parent.name}: " + "\n".join(events[-20:]))
        raise AssertionError(pair)
    art, matches, rollbacks = [], [], 0
    for slot in range(2):
        path = pair / f"p{slot + 1}/port.log"
        log = path.read_text(errors="replace")
        installed = {target: [kind for _, name, parts in posts[slot] if name == target for kind in parts]
                     for target in (MAIN, CSS, SSS)}
        for target, kinds in installed.items():
            for kind, label in NAMES.items():
                assert (f"menu mods: applied {label} on {target}" in log) == (kind in kinds), (path, kind)
        assert "scene: major 08 minor 00" in log and "slippi menus: on" in log, path
        targets = (MAIN, CSS, SSS) if slot == 0 else (MAIN, CSS)
        art.append({name: archive_read(log, name, bool(installed[name])) for name in targets})
        match, successful_rollbacks = game_results(log, path)
        matches.append(match)
        rollbacks += successful_rollbacks
    assert matches[0] == matches[1], matches
    assert rollbacks > 0, f"{pair.name} never exercised rollback"
    print(f"{pair.name}: identical peer setup hashes {matches[0][0]} and matching final state digests")
    return art


def main():
    disc = require_disc(sys.argv[1])
    if disc is None:
        return 77
    # Keep the archives, scripts and logs alongside other game-test artifacts.
    out = Path(tempfile.mkdtemp(prefix="mu-menu-direct-", dir=Path.cwd()))
    print(f"Menu Direct fixture artifacts in {out}", flush=True)
    exe, iso, dll = map(Path, disc)
    extractor = Path(sys.argv[2])
    posts = list(prepare(out, iso, extractor))
    check_clean_profile(exe, iso, dll, out, extractor)
    control = check_pair(exe, iso, dll, out / "default", ((), ()))
    mixed = check_pair(exe, iso, dll, out / "mixed", (posts[2:], posts[:2]))
    assert control[0][MAIN] == control[1][MAIN] == mixed[1][MAIN]
    assert control[0][CSS] == control[1][CSS]
    assert mixed[0][CSS] != mixed[1][CSS], "the peers must use different CSS backgrounds"
    for slot, targets in enumerate(((MAIN, SSS, CSS), (CSS,))):
        for name in targets:
            assert mixed[slot][name] != control[slot][name], (slot, name)
    print("PASS: the clients loaded different CSS backgrounds; the stage picker also loaded its "
          "custom stage select and main menu, and the unchanged screens matched Default")


if __name__ == "__main__":
    sys.exit(main())
