"""Exercise installed draw parts in mirror matches, replay playback and a lagged pair."""

import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc, shared_sysgen_dir
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent
from companion_texture_diagnostic import read_disc_file
from css_shield_picker_test import png
from match_digest_test import FRAMES, read_digest_csv, rows_digest
from p2p_pair_test import check_delayed_logs

RECORDED_FOX = "cec9623d3f09b2c66297dd90773ec68b94a3dc85a68b9f59dd260bd15a913cd5"


def fox_parts(iso, fixture):
    ef = read_disc_file(Path(iso), "EfFxData.dat")
    blue = (fixture / "real-files/17101.dat").read_bytes()
    shine = bytearray(ef)
    for offset in (0x1C208, 0x1C36C, 0x1C3AD, 0x1C78C, 0x1CA2C, 0x1CAAD, 0x1CAED, 0x1CF18, 0x1CFEC, 0x1D02D):
        shine[32 + offset] = blue[32 + offset]
    # Blue Laser Ring's Shine changes render passes. Tint those materials blue as well.
    for offset in (0x1C1F4, 0x1C720, 0x1C74C, 0x1C778, 0x1CF04):
        shine[32 + offset:35 + offset] = bytes.fromhex("202cff")
    # The hexagon also uses direct RGBA6 vertex colors. Keep its alpha and indices.
    for offset in (0x1C280, 0x1C8C0, 0x1C9C0, 0x1CF80):
        at = 32 + offset
        while shine[at] in (0x90, 0x98):
            count, = struct.unpack_from(">H", shine, at + 1)
            at += 3
            for vertex in range(count):
                color = at + vertex * 4 + 1
                packed = (7 << 18) | (12 << 12) | (63 << 6) | (shine[color + 2] & 0x3F)
                shine[color:color + 3] = packed.to_bytes(3, "big")
            at += count * 4

    ring = bytearray(ef)
    # The muzzle ring shares this intensity image with Fire Fox.
    start = 32 + 0x18980
    ring[start:start + 1024] = bytes(value // 2 for value in ring[start:start + 1024])

    pl = read_disc_file(Path(iso), "PlFx.dat")
    laser = bytearray(pl)
    for start in (0x13E00, 0x13EA0, 0x13F40):
        for vertex in range(23):
            color = 32 + start + 4 + 4 * vertex
            assert pl[color:color + 2] == b"\xfc\x00"
            laser[color:color + 2] = b"\x83\xff"

    gun = bytearray(pl)
    # Stretch the barrel's 130 referenced XYZ entries and leave the following bytes intact.
    for vertex in range(130):
        position = 32 + 82144 + vertex * 6
        x, y, z = struct.unpack_from(">hhh", pl, position)
        struct.pack_into(">hhh", gun, position, 3 * x // 2, 3 * y // 2, 5 * z // 4)
    return [
        ("EfFxData.dat", "Fox", "Shine", "color model", shine),
        ("EfFxData.dat", "Fox", "Shared effects", "texture", ring),
        ("PlFx.dat", "Fox", "Laser", "model", laser),
        ("PlFx.dat", "Fox", "Blaster model", "model", gun),
    ]


def sword_parts(iso):
    data = bytearray(read_disc_file(Path(iso), "PlMs.dat"))
    data[32 + 0x38A8 + 0x78 + 8:32 + 0x38A8 + 0x78 + 17] = bytes.fromhex("f030ff304000ff5020")
    return [("PlMs.dat", "Marth", "Sword trail", "color", data)]


def stage_profile(folder, parts, port):
    mods = folder / "CosmeticMods"
    mods.mkdir(parents=True)
    assets = []
    picks = {}
    for target, character, part, channels, data in parts:
        digest = hashlib.sha256(data).hexdigest()
        field = sum({"color": 1, "texture": 2, "model": 4}[channel] for channel in channels.split())
        stored = f"{digest}.dat"
        (mods / stored).write_bytes(data)
        assets.append(dict(id=digest, name=part, kind="effect_visual", target_path=target, character=character,
                           costume=part, sha256=digest, stored_path=stored,
                           source={"kind": "standalone_effect", "id": f"effect-part:{field}:{target}:{part}:{digest}"}))
        slots = picks.setdefault(target, {}).setdefault(part, [{} for _ in range(5)])
        slots[port] = dict.fromkeys(channels.split(), digest)
    state = dict(schema_version=1, catalog=dict(schema_version=1, assets=assets),
                 profile=dict(schema_version=1, enabled=True, selections={}, effect_picks=picks))
    (mods / "state.json").write_text(json.dumps(state), encoding="utf-8")


def logs(folder):
    return "\n".join((folder / name).read_text(errors="replace") for name in ("port.log", "log.txt"))


def draws(log, target, kind, port, status, offsets=None, rolled_back=False):
    loads = r"[1-9]\d*" if rolled_back else r"\d+"
    offsets_seen = {int(value, 16) for value in re.findall(
        rf"\[effect draw\] {re.escape(target)} kind={kind} port={port} {status} offset=([0-9a-f]+) loads={loads}", log)}
    return bool(offsets_seen if offsets is None else offsets_seen.intersection(offsets))


def verify_fox(log, picked, standard, rolled_back=False):
    # A material color read, a muzzle texture upload, an airborne projectile display
    # list and a gun vertex array. Assert the source on each actual render call.
    for target, kind, offsets in (
        ("EfFxData.dat", 0, {0x1C1F0, 0x1C71C, 0x1C748, 0x1C774, 0x1CF00}),
        ("EfFxData.dat", 2, {0x1C280, 0x1C8C0, 0x1C9C0, 0x1CF80}),
        ("EfFxData.dat", 1, {0x18980}),
        ("PlFx.dat", 2, {0x13E00, 0x13EA0, 0x13F40}),
        ("PlFx.dat", 2, {82144}),
    ):
        for port, status in ((picked, "pick"), (standard, "Standard")):
            assert draws(log, target, kind, port, status, offsets, rolled_back), (target, kind, port, status, offsets)


def play(exe, iso, dll, folder, artifacts, extra, capture=False):
    folder.mkdir(exist_ok=True)
    (folder / "settings.ini").write_text("modsparticles 1\ndiscordon 0\n", encoding="ascii")
    env = fresh_env("MELEE_TEST_", "SLIPPI_", **OFFLINE_STUBS, MELEE_GAME_DLL=str(dll),
                    MELEE_NO_GC_ADAPTER="1", MELEE_TEST_TRACE_EFFECT_PICKS="1")
    args = ["--load-settings", "--fast", "--time-base", "0", "--input-delay", "0", "--fighters-dir", "none",
            "--rng-seed", "0x12345678", "--state-digest", str(folder / "digest.csv"),
            "--replay-dir", str(folder / "replays"), "--backend", "d3d12", "--window", "1280x720",
            "--aspect", "16:9"]
    if capture:
        env["MELEE_TEST_CAPTURE_MATCH_FRAME"] = "160"
        args += ["--capture", str(folder / "match.ppm"), "--capture-burst", "90"]
    with launch_agent(exe, iso, folder, timeout=120, env=env, cwd=folder,
                      extra=[*args, *extra]) as game:
        result = game.wait()
        log = logs(folder)
        (artifacts / f"{folder.name}.log").write_text(log, encoding="utf-8")
        assert result == 0 and not game.timed_out, log[-3000:]
    return log


def script(path, moves):
    rows = ["@match"]
    for frame, buttons in moves:
        rows.extend(f"{frame} p={port} {buttons}" for port in (1, 2))
        rows.extend(f"{frame + 3} p={port}" for port in (1, 2))
    path.write_text("\n".join(rows) + "\n", encoding="ascii")


def digest(folder):
    path = folder / "digest.csv"
    rows = read_digest_csv(path, path.read_text(encoding="utf-8-sig"))
    assert len(rows) >= FRAMES, len(rows)
    return rows_digest(rows)


def visual(exe, iso, dll, root, artifacts, parts):
    pad = root / "fox.txt"
    script(pad, [(176, "sy=-127 B"), (213, "B"), (270, "B"), (335, "sy=-127 B"), (395, "B")])
    match = ["--boot-match", "--match", "32:2:2/x1", "--script", str(pad), "--frames", "1100"]
    vanilla, modded, replay, sword = [root / name for name in ("standard", "fox", "replay", "sword")]
    stage_profile(modded, parts, 1)
    play(exe, iso, dll, vanilla, artifacts, match)
    fox_log = play(exe, iso, dll, modded, artifacts, [*match, "--record-native"], capture=True)
    captures = sorted(modded.glob("match_*.ppm"))
    assert len(captures) == 90, len(captures)
    for index in (6, 9, 12, 14, 16, 19, 21, 24, 52, 56, 59, 63, 67, 71, 77, 82, 86):
        png(artifacts / f"fox-{160 + index:03d}.png", captures[index])
    verify_fox(fox_log, 1, 2)
    standard_digest = digest(vanilla)
    assert digest(modded) == standard_digest == RECORDED_FOX
    print(f"Fox mirror: {FRAMES} match frames match Standard digest {standard_digest}")

    recorded, = (modded / "replays").rglob("*.slp")
    stage_profile(replay, parts, 2)
    replay_log = play(exe, iso, dll, replay, artifacts, ["--replay", str(recorded), "--frames", "1400"])
    verify_fox(replay_log, 2, 1)

    stage_profile(sword, sword_parts(iso), 1)
    script(pad, [(176, "A"), (230, "cy=127"), (295, "A")])
    sword_log = play(exe, iso, dll, sword, artifacts,
                     ["--boot-match", "--match", "32:9:9/x1", "--frames", "500", "--script", str(pad)])
    assert draws(sword_log, "PlMs.dat", 4, 1, "pick")
    assert draws(sword_log, "PlMs.dat", 4, 2, "Standard")
    print("Both Foxes drew their own choices. Replay playback used the viewer's reversed picks. Marth trail matched both slots.")


def pair(exe, iso, dll, root, artifacts, parts):
    for port in (1, 2):
        folder = root / f"p{port}"
        stage_profile(folder, parts if port == 1 else [], 1)
        (folder / "settings.ini").write_text("modsparticles 1\ndiscordon 0\n", encoding="ascii")
    pad = root / "both-foxes.txt"
    pad.write_text("@match\n40 sx=60\n44\n176 sy=-127 B\n179\n213 B\n216\n270 B\n273\n"
                   "335 sy=-127 B\n338\n395 B\n398\n1200 sx=-127\n", encoding="ascii")
    cmd = [sys.executable, "-B", str(ROOT / "tools/p2p_pair.py"), "--exe", str(exe), "--iso", iso,
           "--chars", "2/0:2/1", "--base-port", str(port_base()), "--frames", "3600", "--finish-on-result",
           "--lag-ms", "60", "--jitter-ms", "5", "--out", str(root), "--script", str(pad), "--extra",
           "--sys-dir", str(ROOT / "port/slippi_sys"), "--load-settings", "--fighters-dir", "none"]
    sysgen = shared_sysgen_dir()
    if sysgen is not None:
        cmd += ["--sysgen-data-dir", str(sysgen)]
    env = fresh_env("MELEE_TEST_", "SLIPPI_", **OFFLINE_STUBS, MELEE_GAME_DLL=str(dll),
                    MELEE_TEST_TRACE_EFFECT_PICKS="1")
    result = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True, text=True, errors="replace",
                            timeout=220 * COVERAGE_TIMEOUT_FACTOR)
    report = result.stdout + result.stderr
    (artifacts / "pair.log").write_text(report, encoding="utf-8")
    print(report)
    for port in (1, 2):
        log = logs(root / f"p{port}")
        (artifacts / f"pair-p{port}.log").write_text(log, encoding="utf-8")
    assert result.returncode == 0 and "\nPASS" in report
    assert not check_delayed_logs(root)
    verify_fox(logs(root / "p1"), 1, 2, rolled_back=True)
    assert "[effect draw]" not in logs(root / "p2"), "Standard peer drew a local override"


def main():
    disc = require_disc(sys.argv[1])
    fixtures = os.environ.get("MU_FX_SLOTS_DIR")
    if disc is None or not fixtures:
        print("skipped: requires the NTSC 1.02 disc and MU_FX_SLOTS_DIR")
        return SKIP
    exe, iso, dll = disc
    with tempfile.TemporaryDirectory(prefix="mu-effect-owner-") as temp:
        root = Path(temp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        test = visual if sys.argv[2] == "draw" else pair
        test(exe, iso, dll, root, artifacts, fox_parts(iso, Path(fixtures)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
