"""Direct agreement, lock-in file leases, and replay refusal for a disc-derived fighter."""
import argparse
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import time

from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, port_base, require_disc
from agent_launch import launch_agent
from fieldmap.slp_items import item_events
from online_quad import direct_games_done, main as run_pair, parse_log, parse_slp
from replay_compare import parse_slp as replay_frames
from run_tests import shared_sysgen_dir

sys.path.insert(0, str(ROOT / "tools/mexft"))
from mxdt import Dat, Disc, joint_at, texture_of, write_png


FIXTURES = Path(__file__).resolve().parent / "fixtures"
NAME = "Pichu Stand-In"
FIGHTER_FILE = "GmRstT103Pc.dat"  # A gameplay archive with a former presentation-only name.
COSTUME_FILE = "T103PlPcNr.dat"
CSS_ENTRY = "360 A\n368\n@scene 8:0\n0\n80 A\n88\n300 START\n308\n410 Z\n418\n460 START\n468\n510 A\n518\n"


def fixture(iso, root):
    folder = root / "fighters" / "pichu"
    folder.mkdir(parents=True)
    manifest = json.loads((FIXTURES / "data_fighter.json").read_text(encoding="utf-8"))
    (folder / "fighter.json").write_text(json.dumps(manifest), encoding="ascii")
    disc = Disc(iso)
    for retail in ("PlPc.dat", "PlPcAJ.dat", "PlPcNr.dat", "GmRstMPc.dat"):
        (folder / (FIGHTER_FILE if retail == "PlPc.dat" else "T103" + retail)).write_bytes(disc.read(retail))
    dat = Dat(disc.read("MnSlChr.usd"))
    # As in the grid proof, take the retail Pichu tile from select's animated icon joint.
    joint = joint_at(dat, dat.ptr(dat.roots["MnSelectChrDataTable"] + 0x40), 0x0C)
    dobj = dat.ptr(joint + 0x10)
    while dobj is not None:
        material = dat.ptr(dobj + 8)
        texture = dat.ptr(material + 8) if material is not None else None
        while texture is not None:
            image = dat.ptr(texture + 0x4C)
            if image is not None and dat.u32(image + 8) >= 4:
                write_png(folder / "icon.png", *texture_of(dat, image, dat.ptr(texture + 0x50)))
                return folder
            texture = dat.ptr(texture + 4)
        dobj = dat.ptr(dobj + 4)
    raise AssertionError("Pichu icon was absent from the NTSC 1.02 CSS archive")


def edit_byte(path):
    original = path.read_bytes()
    # The header's last word is padding. Different bytes still constitute a valid DAT.
    at = 0x1F
    updated = original[:at] + bytes([original[at] ^ 1]) + original[at + 1:]
    before = path.stat()
    path.write_bytes(updated)
    os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))


def log_at(root):
    return (root / "port.log").read_text(encoding="utf-8", errors="replace")


def check_moves(replay, fighter_port, kirby_port):
    events, declared = item_events(replay)
    assert declared, replay
    articles = {(event["kind"], event["owner"]) for event in events}
    _, states, _ = replay_frames(replay)
    fighter = [frame[(fighter_port, 0)] for _, frame in sorted(states.items())]
    actions = {state["state"] for state in fighter}
    # Pichu's SpecialN and SpecialLwStart, and the game-wide Rebirth state.
    assert {341, 359, 12} <= actions, (replay, actions)
    assert fighter[0]["stocks"] == 4 and any(s["state"] == 12 and s["stocks"] == 3 for s in fighter), replay
    # Pichu Thunder and Thunder Jolt, and the Kirby-copy Thunder Jolt kinds.
    assert {(82, fighter_port), (91, fighter_port)} <= articles, (replay, articles)
    assert {(149, kirby_port), (150, kirby_port)} & articles, (replay, articles)
    print(f"{replay.parent.name}: both Pichu specials, Kirby's copied article, KO and respawn", flush=True)


def direct(exe, iso, root, base_env, case, *, capture=False):
    shared = case == "shared"
    picks = (34, 4) if case != "different" else (34, 34)
    scripts = []
    env = dict(base_env, MELEE_ONLINE_TEST_TIMER="12" if shared else "3")
    changed = None
    for slot, pick in enumerate(picks):
        player = root / f"p{slot + 1}"
        player.mkdir(parents=True)
        (player / "settings.ini").write_text("discordon 0\nmodsfighters 1\n", encoding="ascii")
        fighter = None if case == "missing" and slot else fixture(iso, player)
        if case == "different" and slot:
            edit_byte(fighter / FIGHTER_FILE)
        if shared and slot == 0:
            changed = fighter / COSTUME_FILE
        pad = player / "pad.txt"
        moves = (FIXTURES / f"data_fighter_p{slot + 1}.txt").read_text(encoding="ascii") if shared else ""
        if not shared and pick == 34:
            moves = "570 B\n576\n620 A\n626\n650 START\n656\n820 A\n826\n850 START\n856\n940 A\n946\n970 START\n976\n"
        pad.write_text(CSS_ENTRY + moves, encoding="ascii")
        scripts.append(str(pad))
        env[f"QUAD_SLOT{slot}_CWD"] = str(player)
        env[f"QUAD_SLOT{slot}_ENV"] = f"MELEE_TEST_CSS_CHAR={pick}"
        if not shared and pick == 34:
            retail = "-2.65,11.5" if slot == 0 else "4.4,4.3"
            env[f"QUAD_SLOT{slot}_ENV"] += f" MELEE_TEST_CSS_HAND=18.5,4.3,0;{retail},690"
    if shared or capture:
        env["MELEE_TEST_SETUP_APPROVAL_DELAY_MS"] = "2800"
    flipped = False

    def ready(logs):
        nonlocal flipped
        if shared and not flipped and all("online fighters: pinned" in log for log in logs):
            assert all("every peer that checks agrees" not in log for log in logs), "mutation missed the lock-in window"
            edit_byte(changed)
            flipped = True
        return direct_games_done(logs, 1, replays=True) and all("online: fighter model draws by port:" in log for log in logs)

    args = ["--slippi-direct", "--engines", str(exe), "--scripts", ",".join(scripts), "--iso", str(iso),
            "--frames", "2450", "--out", str(root), "--base-port", str(port_base(68)),
            "--lag-ms", "40" if shared else "0", "--stagger", "0.15", "--timeout", "65"]
    for slot in (1, 2):
        folder = root / f"p{slot}" / "fighters"
        extra = f'--fighters-dir "{folder.as_posix()}"' if folder.is_dir() else "--fighters-dir none"
        if capture and slot == 1:
            extra += (f' --capture "{(root / "dimmed.ppm").as_posix()}" --capture-sim-frame 1000'
                      ' --backend d3d11 --scale 2 --window 960x720 --aspect 4:3')
        args += [f"--extra-p{slot}", extra]
    args += ["--extra", "--resume", "online", "--load-settings", "--online-delay", "2", "--test-stage", "32",
             "--sysgen-data-dir", str(shared_sysgen_dir(root / "sysgen"))]
    status = run_pair(args, environ=env, ready=ready)
    assert status == 0, (case, root)
    replays, setups = [], []
    for slot, pick in enumerate(picks):
        player = root / f"p{slot + 1}"
        log = log_at(player)
        hashes = re.findall(r"setup hash ([a-f0-9]{16}): every peer that checks agrees", log)
        assert len(hashes) == 1, (case, slot, hashes)
        setups.append(hashes[0])
        stats = parse_log(player / "port.log")
        assert stats["compared"] > 0 and stats["mismatched"] == 0, (case, slot, stats)
        replay, = player.rglob("*.slp")
        replays.append(replay)
        _, fighters, _ = parse_slp(replay)
        actual = sorted(char for _, char, _ in fighters)
        if shared:
            assert flipped and stats["rollbacks"] > 0 and actual == [4, 26], (slot, stats, fighters)
            assert b"nucleusFighters" in replay.read_bytes() and NAME.encode() in replay.read_bytes(), replay
            ports = {char: port - 1 for port, char, _ in fighters}
            check_moves(replay, ports[26], ports[4])
        else:
            assert actual == ([4, 4] if case == "missing" else [4, 9]), (case, slot, fighters)
            if pick == 34:
                assert "icon greyed out" in log and "pick (id 26) is unlocked" in log, (case, slot, player)
                assert "refused a greyed-out fighter pick" in log, (case, slot, player)
            else:
                assert "installed fighters' icons on the grid" not in log, player
            assert "received selections" in log and not re.search(r"received selections.*\(char 26 ", log), player
    assert setups[0] == setups[1], (case, setups)
    return replays[0]


def playback(exe, iso, root, env, replay, *, added, installed):
    start = time.monotonic()
    root.mkdir(parents=True)
    if installed:
        fixture(iso, root)
    (root / "settings.ini").write_text("discordon 0\nmodsfighters 1\n", encoding="ascii")
    args = ["--load-settings", "--headless", "--fast", "--frames", "600", "--replay", str(replay),
            "--fighters-dir", str(root / "fighters") if installed else "none",
            "--replay-dir", str(root / "replays"), "--sysgen-data-dir", str(shared_sysgen_dir(root / "sysgen"))]
    with launch_agent(exe, iso, root, timeout=25, env=env, extra=args) as game:
        code = game.wait()
        assert not game.timed_out, root
    log = log_at(root)
    if added:
        assert code == 5 and f"recorded with an added fighter ({NAME})" in log, (code, root)
        assert "replay: match starts" not in log and not list(root.rglob("*.slp")), root
    else:
        assert code == 0 and "replay: match starts, stage 32" in log and "replay: playback finished" in log, (code, root)
    print(f"{root.name}: exit {code} in {time.monotonic() - start:.2f} s", flush=True)


def queue_rosters(exe, iso, root, env, modes=("RANKED", "UNRANKED")):
    for mode in modes:
        player = root / mode.lower()
        fixture(iso, player)
        (player / "settings.ini").write_text("discordon 0\nmodsfighters 1\n", encoding="ascii")
        pad = player / "pad.txt"
        pad.write_text("100 A\n106\n", encoding="ascii")
        args = ["--resume", "online", "--load-settings", "--headless", "--fast", "--time-base", "1",
                "--frames", "440", "--script", str(pad), "--fighters-dir", str(player / "fighters"),
                "--sysgen-data-dir", str(shared_sysgen_dir(root / "sysgen")),
                "--local-peer", f"0:{port_base(68)}:127.0.0.1:{port_base(69)}"]
        with launch_agent(exe, iso, player, timeout=25, env=dict(env, **{f"MELEE_TEST_{mode}_CSS": "1"}), extra=args) as game:
            assert game.wait() == 0 and not game.timed_out, player
        log = log_at(player)
        assert "scene: major 08 minor 00" in log and NAME in log, player
        assert "installed fighters' icons on the grid" not in log, player


def teams(exe, iso, root, base_env):
    # P2 tries the second fighter before the lists arrive. Only P4 lacks
    # that copy. P1's shared fighter must still make it through setup.
    env = dict(base_env, MELEE_ONLINE_TEST_TIMER="10")
    options = []
    for slot, pick in enumerate((26, 27, 2, 20)):
        player = root / f"p{slot + 1}"
        fighter = fixture(iso, player)
        if slot != 3:
            other = fighter.with_name("second")
            other.mkdir()
            for data in fighter.glob("*.dat"):
                (other / data.name.replace("T103", "T104")).write_bytes(data.read_bytes())
            manifest = (fighter / "fighter.json").read_text()
            (other / "fighter.json").write_text(manifest.replace("T103", "T104").replace(NAME, "Second"))
        (player / "settings.ini").write_text("discordon 0\nmodsfighters 1\n")
        env[f"QUAD_SLOT{slot}_CWD"] = str(player)
        options += [f"--extra-p{slot + 1}", f'--fighters-dir "{fighter.parent.as_posix()}" --online-test teams:{pick}']
    env["QUAD_SLOT1_ENV"] = "MELEE_TEST_REPICK=9"
    args = ["--players", "4", "--engines", str(exe), "--iso", str(iso), "--frames", "2800",
            "--out", str(root), "--base-port", str(port_base(68)), "--lag-ms", "40", "--stagger", "0.2",
            "--timeout", "100", *options, "--extra", "--load-settings", "--headless", "--online-delay", "2",
            "--test-stage", "32", "--sysgen-data-dir", str(shared_sysgen_dir(root / "sysgen"))]
    status = run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 1, replays=True))
    assert status == 0, root

    setups = set()
    for slot in range(4):
        player = root / f"p{slot + 1}"
        log = log_at(player)
        if slot == 1:
            assert "pick (id 27) is unlocked: P4 needs the same fighter." in log, player
        assert not re.search(r"received selections.*\(char 27 ", log), player
        assert "online fighters: pinned P1's " in log and NAME in log, player
        setup, = re.findall(r"setup hash ([a-f0-9]{16}): every peer that checks agrees", log)
        setups.add(setup)
        stats = parse_log(player / "port.log")
        assert stats["compared"] > 0 and stats["rollbacks"] > 0 and stats["mismatched"] == 0, stats
        replay, = player.rglob("*.slp")
        is_teams, picks, stage = parse_slp(replay)
        assert is_teams and stage == 32 and [c for _, c, _ in picks] == [26, 9, 2, 20], picks
        assert b"nucleusFighters" in replay.read_bytes() and NAME.encode() in replay.read_bytes(), replay
    assert len(setups) == 1, setups


def check(exe, iso, dll, root, cases, capture):
    env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "MELEE_NET_", "QUAD_SLOT", "SLIPPI_",
                    MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1", **OFFLINE_STUBS)
    env["MELEE_TEST_MODS_SCOPE"] = "fighters"
    for case in cases:
        start = time.monotonic()
        if case == "teams":
            teams(exe, iso, root / case, env)
        elif case == "queues":
            queue_rosters(exe, iso, root / case, env)
        else:
            replay = direct(exe, iso, root / case, env, case, capture=capture and case == "different")
            if case == "shared":
                for installed in (True, False):
                    playback(exe, iso, root / f"refused-{int(installed)}", env, replay, added=True, installed=installed)
            if case == "missing":
                playback(exe, iso, root / "retail-playback", env, replay, added=False, installed=True)
        print(f"{case}: passed in {time.monotonic() - start:.2f} s", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("exe")
    ap.add_argument("cases", nargs="*", choices=("shared", "missing", "different", "queues", "teams"))
    ap.add_argument("--out", type=Path)
    ap.add_argument("--capture", action="store_true")
    args = ap.parse_args()
    install = require_disc(args.exe)
    if install is None:
        return SKIP
    cases = args.cases or ("shared", "missing", "different", "queues")
    if args.out is not None:
        check(*install, args.out.resolve(), cases, args.capture)
    else:
        with tempfile.TemporaryDirectory(prefix="mu_data_fighter_") as work:
            check(*install, Path(work), cases, args.capture)
    return 0


if __name__ == "__main__":
    sys.exit(main())
