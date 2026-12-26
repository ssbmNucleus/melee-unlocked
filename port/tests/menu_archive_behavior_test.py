"""Pin the menu archive from a Gallery action through the bytes copied to the CSS."""
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import threading
import time

from menu_archive_site import site
from slippi_chat_pair_test import CONNECT

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import game_pace
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent
from companion_texture_diagnostic import read_disc_file
from game_launch import OFFLINE_STUBS, fresh_env, port_base, require_disc, shared_shader_dir, shared_sysgen_dir
from online_quad import direct_games_done, main as run_pair

MENU_BASE, MENU_END = 0x64000000, 0x66000000
TRACE = "archive trace: "
OPENED = "named content: /mnslchr.usd opens entry"
CSS_BEGIN = TRACE + "begin /mnslchr.usd"
VS = [(150, "B"), (260, "B"), (410, "DD"), (480, "A"), (570, "A")]
VANILLA_VS = [(150, "START"), (260, "START"), *VS[2:]]
MODS = [(150, "B"), (260, "B"), (410, "DD"), (470, "DD"), (560, "A")]
BROWSE = MODS + [(680, "A"), *[(t, "DD") for t in (760, 800, 840, 880)], (1000, "A")]
GALLERY_EXIT = [(1700, "B"), (1780, "B"), (1860, "B"), (1940, "B"), (2140, "DU"), (2250, "A"), (2350, "A")]
# Leave the main menu for the title screen, then reload it without reopening the Gallery.
REPLACE_EXIT = GALLERY_EXIT[:4] + [(2040, "B"), (2280, "START"), (2450, "DD"), (2570, "A"), (2690, "A")]


def manage(log, category):
    # Manage lists the categories an earlier run of the same profile logged as on, in that order.
    row = re.search(r"mods menu: categories: (.+?) on\b", log)[1].split(", ").index(category)
    return MODS + [(640, "DD"), (700, "A"), *[(780 + 40 * i, "DD") for i in range(row)], (1020, "A")]


def pads(steps):
    return "".join(f"{frame} {button}\n{frame + 6}\n" for frame, button in steps)


def variants(retail):
    # The retail menu joint's 128x200 IA8 door texture, shared by all four player panels.
    # Keep its alpha and the rest of the archive, including its topology and symbol tables.
    image = 0x349734
    start, width, height, fmt = struct.unpack_from(">IHHI", retail, 32 + image)
    assert (start, width, height, fmt) == (0x2F740, 128, 200, 3), "expected retail NTSC 1.02 CSS"
    start += 32
    end = start + width * height * 2
    files = []
    for tone in (0, 255):
        copy = bytearray(retail)
        copy[start + 1:end:2] = bytes([tone]) * (width * height)
        files.append(bytes(copy))
    assert len(set([retail, *files])) == 3
    broken = bytearray(retail)
    size = struct.unpack_from(">I", retail, 4)[0]
    relocation = struct.unpack_from(">I", retail, 32 + size)[0]
    struct.pack_into(">I", broken, 32 + relocation, size + 1)
    return (*files, bytes(broken))


def door_overlay(retail, download):
    """Expected retail-derived fixture with the replacement IA8 door and every other asset intact."""
    size, relocations = struct.unpack_from(">2I", retail, 4)
    data_end = 32 + size
    original_relocs = struct.unpack_from(f">{relocations}I", retail, data_end)
    output = bytearray(retail[:data_end])
    output.extend(bytes(-len(output) % 32))
    pixel_start = len(output) - 32
    output.extend(download[32 + 0x2f740:32 + 0x2f740 + 128 * 200 * 2])
    image = len(output) - 32
    output.extend(struct.pack(">IHH4I", pixel_start, 128, 200, 3, 0, 0, 0))
    doors = (0x34a06c, 0x34a12c, 0x349d6c, 0x349e2c, 0x349a6c, 0x349b2c, 0x34976c, 0x34982c)
    for tobj in doors:
        struct.pack_into(">I", output, 32 + tobj + 0x4c, image)
    output.extend(struct.pack(f">{relocations + 1}I", *sorted((*original_relocs, image))))
    output.extend(retail[data_end + relocations * 4:])
    struct.pack_into(">3I", output, 0, len(output), image + 24, relocations + 1)
    return bytes(output)


def seed(folder, data, digest=None, file_id=101):
    store = folder / "MenuMods"
    store.mkdir(parents=True, exist_ok=True)
    key = f"m{file_id}"
    (store / f"{key}.dat").write_bytes(data)
    record = {"id": key, "target": "MnSlChr.usd", "file_id": file_id, "mod_id": file_id + 100,
              "name": "First CSS" if file_id == 101 else "Second CSS",
              "size": len(data), "sha256": digest or sha256(data).hexdigest()}
    (store / "installed.json").write_text(json.dumps({"mods": [record]}), encoding="ascii")


def settings(profile, enabled=True):
    profile.mkdir(parents=True, exist_ok=True)
    (profile / "settings.ini").write_text(
        f"startup 0\ndiscordon 0\nvolume 0\nmodsmenus {int(enabled)}\n", encoding="ascii")


def ordered(log, *markers):
    position = 0
    for marker in markers:
        position = log.find(marker, position)
        assert position >= 0, f"missing or out-of-order log event: {marker}"
        position += len(marker)


def check_archive_copy(log, data, entry, start, address, count, digest):
    offset = int(address, 16) - start
    assert 0 <= offset and 0 < count <= len(data) - offset, (entry, offset, count)
    assert sha256(data[offset:offset + count]).hexdigest() == digest, (entry, address, count, digest)
    # The host copies the file bytes. Completion includes any 32-byte alignment padding.
    requested = (count + 31) & ~31
    ordered(log, TRACE + f"DVD open {entry} {start:08X} {len(data)}\n",
            TRACE + f"DVD queue {address} {requested}\n", TRACE + f"copy {entry} {address} {count} {digest}\n",
            TRACE + f"DVD complete {address} {requested}\n")
    return offset


def observe(log, data, source, language="usd", *, need_refresh=True):
    path = "/mnslchr." + language
    pattern = re.escape(TRACE + "lookup " + path) + r" (\d+) ([\dA-F]+) (\d+)"
    lookups = list(re.finditer(pattern, log))
    assert lookups, f"no actual lookup of {path}"
    # Only look at the latest entry. A live replacement can change the entry within a single run.
    entry, start, length = lookups[-1].groups()
    at = int(start, 16)
    assert int(length) == len(data)
    assert {"menu": MENU_BASE <= at < MENU_END, "disc": at < MENU_BASE}[source], (source, start)
    if need_refresh and language == "usd":
        refresh = log.rfind(CSS_BEGIN, 0, lookups[-1].start())
        assert refresh >= 0, "missing synchronous refresh before US character select"
        end = log.index(TRACE + f"end {path}", lookups[-1].end())
        visit = log[refresh:end]
        ordered(visit, CSS_BEGIN, TRACE + f"lookup {path} {entry}",
                TRACE + f"DVD open {entry} {start}", TRACE + f"lookup {path} {entry}",
                TRACE + f"DVD open {entry} {start}")
    else:
        visit = log
    digest_by_range = {}
    for address, size, digest in re.findall(re.escape(TRACE + f"copy {entry} ") + r"([\dA-F]+) (\d+) (\S+)", visit):
        count = int(size)
        offset = check_archive_copy(visit, data, entry, at, address, count, digest)
        digest_by_range[offset] = count
    if language == "usd" and need_refresh:
        assert len(digest_by_range) == 8, "all eight CSS reads must complete inside one archive scope"
        assert len(re.findall(pattern, visit)) == 2, "both CSS lookups must use the same archive scope"
    end = 0
    for offset, count in sorted(digest_by_range.items()):
        assert offset <= end, f"missing archive bytes at {end:#x}"
        end = max(end, offset + count)
    assert end >= len(data), "the full archive was not observed through the DVD callback"
    return {"path": path, "source": source, "entry": int(entry), "start": at, "length": len(data),
            "sha256": sha256(data).hexdigest()}


class Fixture:
    def __init__(self, exe, iso, dll, root):
        self.exe, self.iso, self.root = exe, iso, root
        self.clean = read_disc_file(iso, "MnSlChr.usd")
        self.first, self.second, self.bad = variants(self.clean)
        self.env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "QUAD_SLOT", "SLIPPI_",
                             MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1", MELEE_GAME_DLL=str(dll),
                             MELEE_TEST_TRACE_ARCHIVES="/mnslchr.usd,/mnslchr.dat", **OFFLINE_STUBS)
        self.scale = 1.0
        self.port = port_base(40)
        self.results = {}

    def run(self, name, inputs=VS, *, frames=680, pack=None, digest=None, file_id=101, enabled=True,
            options=(), capture=None, url=None, on_start=None, env_extra=None, installed_parts=None,
            window="640x480", shader_cache=None):
        run = self.root / name
        settings(run, enabled)
        if pack is not None:
            seed(run, pack, digest, file_id)
        if installed_parts:
            shutil.copytree(self.root / installed_parts / "MenuMods", run / "MenuMods")
        script = run / "pad.txt"
        script.write_text((inputs if isinstance(inputs, str) else pads(inputs)) or "0\n", encoding="ascii")
        env = dict(self.env, **(env_extra or {}))
        scale = self.scale if "--fast" not in options else 1.0
        env = game_pace.scaled_env(env, scale)
        if url is not None:
            env["MELEE_TEST_MOD_BROWSER_API"] = url
        sysgen = shared_sysgen_dir(run / "sysgen")
        extra = ["--script", str(script), "--load-settings", "--card-dir", str(run / "card"),
                 "--sysgen-data-dir", str(sysgen), "--sys-dir", str(ROOT / "port/slippi_sys"),
                 "--replay-dir", str(run / "replays"), "--fighters-dir", "none", "--frames", str(frames),
                 "--rng-seed", "1", "--time-base", "1", *options]
        if capture:
            extra += ["--window", window, "--capture", str(run / "screen.ppm"), "--capture-sim-frame", str(capture),
                      "--shader-cache", str(shader_cache or shared_shader_dir(run / "shaders"))]
        else:
            extra += ["--headless"]
        with launch_agent(self.exe, self.iso, run, timeout=95, env=env, cwd=run, extra=extra) as game:
            if on_start:
                on_start(run, game.process)
            status = game.wait()
            assert not game.timed_out and status == 0, f"{name} failed (status={status}); see {run / 'log.txt'}"
        log = (run / "port.log").read_text(errors="replace")
        game_pace.check_pace(log, scale, frames, name)
        return log

    def expect(self, name, log, data, source, *args, capture=False, **kwargs):
        result = observe(log, data, source, *args, **kwargs)
        if capture:
            captures = list((self.root / name).glob("screen*.ppm"))
            if captures:
                ppm, = captures
                header, shape, maximum, pixels = ppm.read_bytes().split(b"\n", 3)
                assert (header, shape, maximum) == (b"P6", b"640 480", b"255")
                assert len(pixels) == 640 * 480 * 3
                result["pixels_sha256"] = sha256(pixels).hexdigest()
        self.results[name] = result
        return result

    def gallery(self):
        self.scale = game_pace.time_scale()
        clean = self.run("clean", capture=660)
        self.expect("clean", clean, self.clean, "disc", capture=True)

        def release_after_main_menu(requested, ready):
            def after_main_menu(run, proc):
                assert requested.wait(55 * COVERAGE_TIMEOUT_FACTOR), "Gallery did not start reading the post"
                stop = time.monotonic() + 13 * COVERAGE_TIMEOUT_FACTOR
                while proc.poll() is None and time.monotonic() < stop:
                    log = (run / "port.log").read_text(errors="replace")
                    opened = log.find("mods menu: Browse, Menus")
                    if opened >= 0 and log.find(TRACE + "main menu refresh", opened) >= 0:
                        ready.set()
                        return
                    time.sleep(.025)
                raise AssertionError("Gallery did not return to the main menu during the download")
            return after_main_menu

        ready = threading.Event()
        with site(self.first, self.second, self.bad, gallery=True, release_download=ready) as (url, _, requested):
            log = self.run("late", BROWSE + [(1100, "DD"), (1200, "A"), (1310, "A")] + GALLERY_EXIT,
                           frames=2470, url=url, on_start=release_after_main_menu(requested, ready))
        self.expect("late", log, self.clean, "disc")
        assert not (self.root / "late/MenuMods/installed.json").exists()
        picks = [(1200, "A"), (1310, "A"), (1470, "A"), (1520, "DD"), (1590, "A")]
        first_overlay = door_overlay(self.clean, self.first)
        second_overlay = door_overlay(self.clean, self.second)
        with site(self.first, self.second, self.bad, gallery=True) as (url, _, _):
            log = self.run("install", BROWSE + [(1100, "DD")] + picks + GALLERY_EXIT,
                           frames=2470, capture=2450, url=url)
            ordered(log, "card 101 offers 1 menu parts", "card 101 installed 1 menu parts",
                    "applied Doors on MnSlChr.usd", OPENED, CSS_BEGIN)
            first = self.expect("install", log, first_overlay, "menu", capture=True)
            log = self.run("replace", BROWSE + [(1100, "DD"), (1140, "DD")] + picks + REPLACE_EXIT,
                           installed_parts="install", frames=2810, capture=2790, url=url)
            ordered(log, "applied Doors on MnSlChr.usd", OPENED, "card 102 installed 1 menu parts",
                    "applied Doors on MnSlChr.usd", OPENED, CSS_BEGIN)
            second = self.expect("replace", log, second_overlay, "menu", capture=True)
            assert first["entry"] != second["entry"] and first["start"] != second["start"]
            log = self.run("remove", manage(log, "Menus") + [(1150, "A"), (1250, "A"), (1350, "A")] + GALLERY_EXIT,
                           installed_parts="replace", frames=2470, url=url)
            ordered(log, "mods menu: Manage, Menus", "Press A again to remove.", "remove menu:doors-m102", TRACE + "lookup /mnslchr.usd")
            self.expect("remove", log, self.clean, "disc")
            log = self.run("bad-download", BROWSE + [(1100, "DD"), (1140, "DD"), (1180, "DD"),
                                                    (1250, "A"), (1370, "A")] + GALLERY_EXIT,
                           frames=2470, url=url)
            assert "card 106 offers 0 menu parts:" in log
            self.expect("bad-download", log, self.clean, "disc")
        # A fresh process loads the actual saved copy, not a separately manufactured manifest.
        # CSS's Back button is at the top right. B acts on the selected fighter.
        log = self.run("restart", VS + [(735, "A"), (905, "A")], frames=1000,
                       options=("--fast",), env_extra={"MELEE_TEST_CSS_HAND": "22,23"}, installed_parts="replace")
        self.expect("restart", log, second_overlay, "menu")
        assert log.count(OPENED) == 1
        assert log.count(CSS_BEGIN) >= 2, "restart fixture did not reopen the archive after leaving CSS"
        ordered(log, "scene: major 02 minor 00", "scene: major 01 minor 00", "scene: major 02 minor 00")
        # Both paths also use ordinary DVD assets outside the CSS extent.
        callbacks = lambda log: set(re.findall(TRACE + r"DVD complete ([\dA-F]+) (\d+)", log))
        assert any(int(a, 16) < MENU_BASE and int(size) > 0 for a, size in callbacks(clean) & callbacks(log))

        captures = {case: self.results[case].get("pixels_sha256") for case in ("clean", "install", "replace")}
        missing = [case for case, digest in captures.items() if digest is None]
        assert not missing, f"missing D3D capture for {', '.join(missing)} (see logs in {self.root})"
        assert len(set(captures.values())) == 3, captures

    def gates(self):
        for name, options, pack, digest, enabled in (
                ("vanilla-only", ("--vanilla-only",), self.first, None, True),
                ("vanilla-game", ("--vanilla-game",), self.first, None, True),
                ("release-gate", (), self.first, None, False),
                ("bad-digest", (), self.first, "0" * 64, True),
                ("bad-dat", (), self.bad, None, True)):
            inputs = VANILLA_VS if name == "vanilla-game" else VS
            log = self.run(name, inputs, pack=pack, digest=digest, enabled=enabled, options=(*options, "--fast"))
            self.expect(name, log, self.clean, "disc")
            assert OPENED not in log, name

        japanese = read_disc_file(self.iso, "MnSlChr.dat")
        log = self.run("japanese", pack=self.first, options=("--fast", "--language", "japanese"))
        self.expect("japanese", log, japanese, "disc", "dat")
        assert CSS_BEGIN not in log

        log = self.run("online-refresh-guard", pack=self.first, options=("--fast",),
                       env_extra={"MELEE_TEST_ONLINE_FORMS": "1"})
        ordered(log, OPENED, CSS_BEGIN + " online=1 replay=0",
                TRACE + "lookup /mnslchr.usd")
        self.expect("online-refresh-guard", log, self.first, "menu")

        log = self.run("online-test", "", frames=500, pack=self.first,
                       options=("--fast", "--online-test", "direct", "--local-peer",
                                f"0:{self.port}:127.0.0.1:{self.port + 1}"))
        assert "slippi menus: off (--online-test)" in log and OPENED not in log
        self.run("record", "", frames=320, options=("--fast", "--boot-match", "--match", "31:11:13", "--record-native"))
        replay, = (self.root / "record/replays").rglob("*.slp")
        log = self.run("replay", "", frames=320, pack=self.first, options=("--fast", "--replay", str(replay)))
        assert "slippi menus: off (--replay)" in log and OPENED not in log

    def online(self):
        pair = self.root / "pair"
        scripts = []
        env = dict(self.env, MELEE_ONLINE_TEST_TIMER="5")
        sysgen = shared_sysgen_dir()
        if sysgen is not None:
            env["MELEE_TEST_SYSGEN_CACHE"] = str(sysgen)
        for slot, fighter in enumerate((0, 8)):
            player = pair / f"p{slot + 1}"
            settings(player)
            if slot == 0:
                seed(player, self.first)
            script = player / "pad.txt"
            script.write_text(CONNECT + pads([(620, "START"), (680, "A"), (760, "START"), (820, "A")]),
                              encoding="ascii")
            scripts.append(str(script))
            env[f"QUAD_SLOT{slot}_CWD"] = str(player)
            env[f"QUAD_SLOT{slot}_ENV"] = f"MELEE_TEST_CSS_CHAR={fighter}"
            env[f"QUAD_SLOT{slot}_EXTRA"] = "--load-settings --card-dir card"
        args = ["--slippi-direct", "--engines", str(self.exe),
                   "--scripts", ",".join(scripts), "--iso", str(self.iso), "--frames", "2775", "--base-port", str(self.port),
                   "--out", str(pair), "--timeout", "100", "--stagger", "0.15", "--extra",
                   "--fighters-dir", "none", "--sys-dir", str(ROOT / "port/slippi_sys"), "--test-stage", "32"]
        assert run_pair(args, environ=env, ready=lambda logs: direct_games_done(logs, 2, replays=True)) == 0
        for slot, (contents, source) in enumerate(((self.first, "menu"), (self.clean, "disc")), 1):
            log = (pair / f"p{slot}/port.log").read_text(errors="replace")
            assert "scene: major 08 minor 00" in log and "slippi: online game starts" in log, f"P{slot}"
            assert "slippi menus: on" in log and "slippi menus: off (--online-test)" not in log, f"P{slot}"
            self.expect(f"p{slot}", log, contents, source)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("exe", type=Path)
    ap.add_argument("case", choices=("gallery", "gates", "online"))
    ap.add_argument("--out", type=Path, default=Path.cwd() / "menu-archive-baseline")
    ap.add_argument("--compare", type=Path, help="check the resulting trace and pixel digests against a saved JSON baseline")
    args = ap.parse_args()
    found = require_disc(args.exe, prefer_build=True)
    if not found:
        return 77
    exe, iso, dll = map(Path, found)
    args.out.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix=f"{args.case}-", dir=args.out.resolve()))
    print(f"Menu archive fixture artifacts in {root}", flush=True)
    fixture = Fixture(exe, iso.resolve(), dll, root)
    getattr(fixture, args.case)()
    trace = root / "baseline.json"
    trace.write_text(json.dumps(fixture.results, indent=2) + "\n", encoding="ascii")
    if args.compare:
        assert trace.read_bytes() == args.compare.read_bytes(), f"baseline differs: {trace}"
    print(f"PASS: {args.case}, archive trace at {trace}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
