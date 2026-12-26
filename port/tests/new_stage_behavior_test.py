"""Pin New Stages' Gallery, native DVD reads, Direct setup, and replay behavior."""
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
from contextlib import ExitStack, contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from math import radians, tan
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import threading
from urllib.parse import urlsplit

from menu_archive_behavior_test import MODS, ROOT, TRACE, VS, check_archive_copy, manage, ordered, pads
from menu_archive_site import png
from css_shield_picker_test import png as convert_capture
from replay_refusal_test import write_slp
from slippi_chat_pair_test import CONNECT

import game_pace
from agent_launch import finish_when, launch_agent, wait_for_log_line
from companion_texture_diagnostic import read_disc_file
from game_launch import OFFLINE_STUBS, fresh_env, port_base, require_disc, shared_sysgen_dir
from online_quad import CODE_HISTORY, PEOPLE, direct_games_done, parse_log


BASE = "GrNLa.dat"
BASE_ID = 32
STAGE_PATH = "/" + BASE.lower()
PUBLISH = f"match content: {STAGE_PATH} plays as"
NAME = "Baseline Stage"
PICK = f"new stages: {NAME} picked; stage kind {BASE_ID}, online token "
PLAYERS = [(2, 0, 1), (9, 0, 18)]
CSS = """740 sx=127
750 sy=127
750 p=2 sy=127
763
763 p=2
780 A
780 p=2 A
790
790 p=2
840 START
850
"""
CUSTOM = """100 R
106
200 sx=-100
220
225 sy=100
255
260 sx=50
277
280 sy=-45
288
390 A
396
"""
BROWSE = MODS + [(680, "A"), *[(t, "DD") for t in (760, 800, 840)], (1000, "A")]


def variant(retail, number):
    # The DAT header's reserved bytes are outside the relocatable payload.
    assert retail[24:32] == bytes(8), "expected the NTSC 1.02 donor's reserved header"
    return retail[:24] + struct.pack(">Q", number) + retail[32:]


def prepare_profile(folder):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "settings.ini").write_text("startup 0\ndiscordon 0\nvolume 0\nmodsnewstages 1\n", encoding="ascii")


def seed(folder, contents, count=1):
    store = folder / "NewStages"
    store.mkdir(exist_ok=True)
    records = []
    for i in range(101, 101 + count):
        stage_id = f"s{i}"
        (store / f"{stage_id}.dat").write_bytes(contents)
        records.append({"id": stage_id, "base": BASE, "name": NAME, "file_id": i, "mod_id": 201,
                        "size": len(contents), "sha256": sha256(contents).hexdigest()})
    (store / "installed.json").write_text(json.dumps({"stages": records}), encoding="ascii")


def pager_capture(path, width, count, height=720):
    header, size, depth, pixels = path.read_bytes().split(b"\n", 3)
    assert (header, size, depth) == (b"P6", f"{width} {height}".encode(), b"255"), path
    assert len(pixels) == width * height * 3

    # Project the MnSlMap.usd camera into the 4:3 frame centered in the capture.
    frame_width, frame_height = 960, 720
    scale = min(width / frame_width, height / frame_height)
    units_y = frame_height / (2 * 106 * tan(radians(12.5)))
    units_x = units_y * (frame_width / frame_height) / (73 / 60)
    center = frame_width / 2 + 11.75 * units_x
    row_y = frame_height / 2 + 14.41 * units_y
    label_y = frame_height / 2 + 15.81 * units_y
    step = 0.7898 * units_x

    def sample(left, top, right, bottom, match):
        hits = []
        for y in range(round(top), round(bottom) + 1):
            row = round(height / 2 + (y - frame_height / 2) * scale) * width
            for x in range(round(left), round(right) + 1):
                p = 3 * (row + round(width / 2 + (x - frame_width / 2) * scale))
                if match(*pixels[p:p + 3]):
                    hits.append((x, y))
        return hits

    def gray(r, g, b):
        return 83 <= r <= 118 and abs(r - g) <= 3 and abs(r - b) <= 3

    marks = sample(center - 4 * step, row_y - 8, center + 4 * step, row_y + 8, gray)
    centers = [center + (i - (count - 1) / 2) * step for i in range(count)]
    shapes = []
    for x in centers:
        mark = [(px, py) for px, py in marks if abs(px - x) < step / 2]
        if not mark:
            shapes.append("missing")
            continue
        xx, yy = zip(*mark)
        fits = 7 <= max(xx) - min(xx) <= 14 and 7 <= max(yy) - min(yy) <= 14
        lit = any(abs(px - x) < 2 and abs(py - row_y) < 2 for px, py in mark)
        shapes.append(("filled" if lit else "hollow") if fits else "bad rect")
    extra = any(all(abs(x - at) >= step / 2 for at in centers) for x, _ in marks)

    label = sample(center - 68, label_y - 9, center + 68, label_y + 9,
                   lambda r, g, b: 75 <= r <= 180 and abs(r - g) <= 12 and abs(r - b) <= 42)
    label_size = max((x for x, _ in label), default=0) - min((x for x, _ in label), default=0)
    prompt_y = frame_height / 2 + 17.8 * units_y
    prompt = sample(center - 90, prompt_y - 4, center + 90, prompt_y + 4,
                    lambda r, g, b: 65 <= r <= 160 and abs(r - g) <= 16 and abs(r - b) <= 45)
    return shapes, extra, len(label) >= 90 and label_size >= 59, len(prompt) >= 150


@contextmanager
def gallery_site(contents, filename=BASE, donor=BASE):
    image = png()
    download_paths = []

    class Gallery(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def handle(self):
            try:
                super().handle()
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_GET(self):
            url = f"http://127.0.0.1:{self.server.server_port}"
            card = {"id": 101, "mod_id": 201, "type": "custom_stage", "title": NAME,
                    "filename": filename, "stage_file": donor, "mod_card_count": 1,
                    "size": len(contents), "sha256": sha256(contents).hexdigest(),
                    "file_url": url + "/stage.dat", "preview_url": url + "/stage.png"}
            path = urlsplit(self.path).path
            if path == "/api/public/v1/cards":
                body = json.dumps({"data": [card], "total": 1}).encode("ascii")
            elif path == "/api/public/v1/cards/101":
                body = json.dumps({"data": card}).encode("ascii")
            elif path == "/stage.dat":
                download_paths.append(path)
                body = contents
            elif path == "/stage.png":
                body = image
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with ThreadingHTTPServer(("127.0.0.1", 0), Gallery) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/api/public/v1", download_paths
        finally:
            server.shutdown()
            worker.join()


def installed(folder):
    store = folder / "NewStages"
    manifest = store / "installed.json"
    stages = json.loads(manifest.read_text(encoding="ascii"))["stages"] if manifest.exists() else []
    result = {}
    for row in stages:
        digest = sha256((store / (row["id"] + ".dat")).read_bytes()).hexdigest()
        assert digest == row["sha256"], row["id"]
        result[row["id"]] = {"base": row["base"], "sha256": digest}
    return result


def read_stage(log, data):
    """Validate the reads copied into game memory and their completion callbacks."""
    lookup = re.escape(TRACE + "lookup " + STAGE_PATH) + r" (\d+) ([\dA-F]+) (\d+)"
    resolved = re.search(lookup, log)
    assert resolved, f"no lookup of {STAGE_PATH}"
    entry, start, length = resolved.groups()
    assert int(length) == len(data), (length, len(data))
    address = int(start, 16)
    source = "custom" if 0x66000000 <= address < 0x67000000 else "disc"
    opened = TRACE + f"DVD open {entry} {start} {length}"
    assert opened in log, f"stage entry {entry} never opened"
    copies = re.findall(re.escape(TRACE + f"copy {entry} ") + r"([\dA-F]+) (\d+) ([\da-f]{64})", log)
    ranges = {}
    for at, count, digest in copies:
        size = int(count)
        offset = check_archive_copy(log, data, entry, address, at, size, digest)
        ranges[offset] = (size, digest)
    end = 0
    for offset, (count, _) in sorted(ranges.items()):
        assert 0 <= offset <= end, f"stage read leaves a gap at {end:#x}"
        end = max(end, offset + count)
    assert end >= len(data), "DVD reads did not cover the stage"
    return {"path": STAGE_PATH, "source": source, "length": len(data), "sha256": sha256(data).hexdigest(),
            "reads": [[offset, count, digest] for offset, (count, digest) in sorted(ranges.items())]}


def replay_footer(tag):
    if tag is None:
        return b"U\x08metadata{}}"
    data = tag.encode("ascii")
    return b"U\x08metadata{U\x0cnucleusStageSU" + bytes([len(data)]) + data + b"}}"


def recorded_stage(replay):
    contents = replay.read_bytes()
    assert contents[:11] == b"{U\x03raw[$U#l"
    raw_end = 15 + struct.unpack_from(">I", contents, 11)[0]
    start = 16 + contents[16]
    assert contents[15] == 0x35 and contents[start] == 0x36
    external, timer = struct.unpack_from(">HI", contents, start + 1 + 4 + 0xE)
    return external, timer, contents[raw_end:]


class Fixture:
    def __init__(self, exe, iso, dll, root):
        self.exe, self.iso, self.dll, self.root = exe, iso, dll, root
        self.dll_hash = sha256(dll.read_bytes()).hexdigest()
        self.retail = read_disc_file(iso, BASE)
        self.first, self.second = (variant(self.retail, n) for n in (1, 2))
        self.results = {}
        self.env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "QUAD_SLOT", "SLIPPI_",
                             MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1", MELEE_GAME_DLL=str(dll),
                             MELEE_TEST_TRACE_ARCHIVES=STAGE_PATH, **OFFLINE_STUBS)
        self.scale = 1.0

    def start(self, name, script, *, frames, stage=None, stage_count=1, options=(), env_extra=None, finish_on_request=False,
              render=False):
        folder = self.root / name
        prepare_profile(folder)
        if stage is not None:
            seed(folder, stage, stage_count)
        (folder / "pad.txt").write_text(script or "0\n", encoding="ascii")
        sysgen = shared_sysgen_dir(folder / "sysgen")
        extra = ["--script", "pad.txt", "--load-settings", "--card-dir", "card",
                 "--sysgen-data-dir", str(sysgen), "--replay-dir", "replays", "--fighters-dir", "none",
                 "--frames", str(frames), "--rng-seed", "1", "--time-base", "1", *options]
        if not render:
            extra.append("--headless")
        env = game_pace.scaled_env(dict(self.env, **(env_extra or {})), self.scale)
        return launch_agent(self.exe, self.iso, folder, timeout=100, extra=extra, env=env,
                            finish_on_request=finish_on_request)

    def finish(self, game, expected=0):
        status = game.wait()
        assert not game.timed_out and status == expected, (status, game.log_path)
        log = game.log_path.read_text(errors="replace")
        if expected == 0:
            self.assert_library(log)
        return log

    def run(self, name, script="", *, frames=400, expected=0, **options):
        with self.start(name, script, frames=frames, **options) as game:
            log = self.finish(game, expected)
        game_pace.check_pace(log, self.scale, frames, name)
        return log

    def assert_library(self, log):
        line = re.search(r"source port: (.*) at [\da-fA-Fx]+, MEM1", log)
        assert line and sha256(Path(line[1]).read_bytes()).hexdigest() == self.dll_hash, "wrong game library"

    def pages(self):
        if os.name == "nt":
            self.scale = game_pace.time_scale()
        cases = (("4x3", 1, 960, "4:3"), ("16x9", 1, 1280, "16:9"),
                 ("21x9", 1, 1680, "21:9"), ("single", 0, 960, "4:3"), ("full-21x9", 44, 1680, "21:9"))
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", self.root))
        pixel_window = {"SDL_VIDEO_HIGHDPI_DISABLED": "1"} if sys.platform == "darwin" else {}
        failures = []
        for name, stages, width, aspect in cases:
            count = 1 + (stages + 28) // 29
            script = pads(VS) + CSS + "@scene 2:1\n200 R\n206\n"
            if count == 3:
                script += "380 R\n386\n"
            log = self.run(name, script, frames=1440, stage=self.first if stages else None, stage_count=stages,
                           render=True, env_extra=pixel_window,
                           options=("--backend", "d3d12", "--window", f"{width}x720", "--aspect", aspect,
                                    "--sys-dir", str(ROOT / "port/slippi_sys"),
                                    "--capture", "screen.ppm", "--capture-every", "60"))
            changes = re.findall(r"new stages: stage select page (\d+) of (\d+)", log)
            assert changes == [(str(page), str(count)) for page in range(2, count + 1)], (name, changes)
            loaded = re.findall(r"loaded pager models and five textures from MuStagePages\.dat", log)
            if len(loaded) != bool(stages):
                failures.append((name, "pager archive loads", len(loaded), bool(stages)))
            captures = {}
            samples = []
            for filename, frame in re.findall(r"captured (.+\.ppm) \(sim frame (\d+)\)", log):
                if int(frame) < 940:
                    continue
                path = self.root / name / filename
                shapes, extra, label, prompt = pager_capture(path, width, count if stages else 0)
                if not stages:
                    page = 0 if not extra and not prompt else -1
                elif extra or shapes.count("filled") != 1 or shapes.count("hollow") != count - 1:
                    page = -1
                else:
                    page = shapes.index("filled") + 1
                if page >= 0 and ((label and prompt) or not stages) and page not in captures:
                    dest = artifacts / f"{name}-page-{page or 1}.png"
                    convert_capture(dest, path)
                    captures[page] = dest
                if not samples or samples[-1][0] != page:
                    samples.append((page, frame, shapes, extra, label, prompt, path))
            expected = list(range(1, count + 1)) if stages else [0]
            if [s[0] for s in samples] != expected or list(captures) != expected:
                for _, frame, _, _, _, _, path in samples:
                    convert_capture(artifacts / f"{name}-diagnostic-{frame}.png", path)
                failures.append((name, expected, [s[:-1] for s in samples], list(captures)))
            for page, path in captures.items():
                print(f"{name}: {count if stages else 0} bubbles, lit page {page}: {path}", flush=True)
        assert not failures, failures

    def stage(self):
        script = pads(VS) + CSS + "@scene 2:1\n" + CUSTOM
        log = self.run("stage", script, frames=1600, stage=self.first, options=("--fast", "--record-native"))
        ordered(log, "new stages: the Versus stage select lists 1 (1 available)",
                "new stages: stage select page 2 of 2", "picked for the next match",
                PUBLISH, TRACE + "lookup " + STAGE_PATH)
        picked = log.index(PICK)
        published = log.index(PUBLISH)
        before = read_stage(log[picked:published], self.retail)
        match = read_stage(log[published:], self.first)
        assert before["source"] == "disc" and match["source"] == "custom"
        replay, = (self.root / "stage/replays").rglob("*.slp")
        external, _, footer = recorded_stage(replay)
        tag = f"{BASE} {match['sha256']} {NAME}"
        assert external == 65535 and b"nucleusStage" in footer and tag.encode("ascii") in footer
        self.results["versus"] = {"selection_preload": before, "match_preload": match,
                                  "recorded_stage": external, "nucleusStage": tag}

    def sudden(self):
        # Set a one-minute stock time limit through VS Rules > Additional Rules.
        rules = VS[:-1] + [(570, "DU"), (620, "DU"), (690, "A"), (800, "DU"), (880, "A"),
                           *[(t, "DL") for t in range(990, 1270, 40)], (1360, "START")]
        css = re.sub(r"(?m)^\d+", lambda m: str(int(m[0]) + 790), CSS)
        log = self.run("sudden", pads(rules) + css + "@scene 2:1\n" + CUSTOM,
                       frames=7100, stage=self.first, options=("--fast", "--record-native"))
        ordered(log, PUBLISH, "scene: major 02 minor 02", "scene: major 02 minor 03")
        assert log.count(PUBLISH) == 1 and "is the stage's own again" not in log
        published = log.index(PUBLISH)
        match = read_stage(log[published:], self.first)
        stage_entry = re.search(r"lookup /grnla.dat (\d+) [\dA-F]+ \d+", log[published:])[1]
        after_vs = log.split("scene: major 02 minor 02", 1)[1]
        assert set(re.findall(r"lookup /grnla.dat (\d+) [\dA-F]+ \d+", after_vs)) == {stage_entry}
        replays = sorted((self.root / "sudden/replays").rglob("*.slp"))
        assert len(replays) == 2
        tag = f"{BASE} {match['sha256']} {NAME}"
        for replay in replays:
            external, _, footer = recorded_stage(replay)
            assert external == 65535 and tag.encode("ascii") in footer
        self.results["sudden-death"] = {"stage": match, "same_alias": True, "recorded_stages": [tag, tag]}

    def gallery(self):
        self.scale = game_pace.time_scale()
        inputs = pads(BROWSE + [(1100, "DD"), (1200, "A"), (1300, "A")])
        root = self.root / "install"
        for name, stage in (("install", self.first), ("replace", self.second)):
            with gallery_site(stage) as (url, downloads):
                log = self.run("install", inputs, frames=1550, env_extra={"MELEE_TEST_MOD_BROWSER_API": url})
                assert "install new stage card 101: installed" in log and downloads == ["/stage.dat"], name
            self.results[name] = installed(root)
            (root / "port.log").rename(root / f"{name}.log")
        assert self.results["install"] == {"s101": {"base": BASE, "sha256": sha256(self.first).hexdigest()}}
        assert self.results["replace"] == {**self.results["install"],
                                          "s101_2": {"base": BASE, "sha256": sha256(self.second).hexdigest()}}

        log = self.run("install", pads(manage(log, "New Stages") + [(1150, "A"), (1250, "A"), (1350, "A")]), frames=1550)
        ordered(log, "mods menu: Manage, New Stages", "mods menu: remove newstage:", ": done")
        self.results["remove"] = installed(root)
        assert self.results["remove"] == {"s101_2": self.results["replace"]["s101_2"]}
        assert not (root / "NewStages/s101.dat").exists()

        for name, stage, filename, donor, count, reason in (
            ("unsupported", b"", "GrNLa.zip", "", 0, "The card does not list a supported replacement stage."),
            ("wrong-base", self.first, "GrNBa.dat", "GrNBa.dat", 1, "collision"),
            ("failed-checks", b"invalid DAT", BASE, BASE, 1, "It is not a stage file the game reads."),
        ):
            with gallery_site(stage, filename, donor) as (url, downloads):
                log = self.run(name, inputs, frames=1550, env_extra={"MELEE_TEST_MOD_BROWSER_API": url})
            assert not installed(self.root / name)
            result = re.search(r"mods menu: install new stage card 101: failed: ([^\r\n]+)", log)
            assert len(downloads) == count and result and reason in result[1], (name, result)
            self.results[name] = {"downloads": count, "reason": result[1]}

    def direct_pair(self, name, *, withdraw=False):
        root = self.root / name
        base_port = port_base(60)
        runners = []
        with ExitStack() as stack:
            for slot, fighter in enumerate((2, 9)):
                profile = root / f"p{slot + 1}"
                user = profile / "user"
                user.mkdir(parents=True)
                player, code, uid = PEOPLE[slot]
                (user / "user.json").write_text(json.dumps({"uid": uid.ljust(28, "0"), "playKey": "testkey-" + uid,
                                                           "connectCode": code, "displayName": player}), encoding="ascii")
                (user / "direct-codes.json").write_text(CODE_HISTORY, encoding="ascii")
                # P1 loses the initial retail game. P2 waits in CSS while P1 picks the stage.
                connected = CONNECT.removesuffix("@matchrt\n0\n")
                if slot == 0:
                    stage_input = "".join(f"{1570 + int(line.split()[0])} {' '.join(line.split()[1:])}\n"
                                          for line in CUSTOM.splitlines())
                    script = connected + "825 sx=127\n1020\n" + pads([(1420, "A"), (1520, "START")]) + stage_input
                else:
                    script = connected + pads([(1420, "A"), (2220, "START")])
                peer = f"{slot}:{base_port + slot}:127.0.0.1:{base_port + (1 - slot)}"
                # The refusal resolves around retrace 2320. Leave nearly ten seconds of
                # observation for an unexpected second start. The agreed case plays its match out.
                frames = 2900 if withdraw else 3600
                runners.append(stack.enter_context(self.start(
                    profile.relative_to(self.root), script, frames=frames, stage=self.first,
                    finish_on_request=not withdraw,
                    options=("--local-peer", peer, "--online-delay", "4"),
                    env_extra={"MELEE_TEST_CSS_CHAR": str(fighter), "MELEE_ONLINE_TEST_TIMER": "8",
                               "MELEE_ONLINE_TEST_STOCKS": "1", "MELEE_NET_LAG_MS": "15"})))
            if withdraw:
                picker = runners[0]
                assert wait_for_log_line(picker.log_path, PICK + "65280", 65, process=picker.process), picker.log_path
                (root / "p2/NewStages/s101.dat").unlink()
            else:
                assert finish_when(runners, lambda logs: direct_games_done(logs, 2)), root
            logs = [self.finish(game) for game in runners]

        assert PICK + "65280" in logs[0], "the native online stage selector did not send the custom token"
        if withdraw:
            refusal = "Everyone needs the same new stage file. Match not started."
            assert refusal in logs[1] and all(PUBLISH not in log for log in logs), root
            assert all(log.count("slippi: online game starts") == 1 for log in logs)
            return {"base": BASE_ID, "sha256": sha256(self.first).hexdigest(), "reason": refusal}

        peers = []
        setup_hashes = []
        for game, log in zip(runners, logs):
            online = parse_log(game.log_path)
            assert online["compared"] > 0 and online["mismatched"] == 0, game.log_path
            published = log.index(PUBLISH)
            setup = list(re.finditer(rf"slippi: match setup teams 0 stage {BASE_ID} rng ", log[:published]))[-1]
            agreed = re.search(r"setup hash ([a-f0-9]{16}): every peer that checks agrees", log[setup.end():published])
            assert agreed, game.log_path
            setup_hashes.append(agreed[1])
            splash = log[setup.end() + agreed.end():published]
            before = read_stage(splash, self.retail)
            match = log[published:]
            ordered(match, PUBLISH, TRACE + "lookup " + STAGE_PATH, "slippi: online game starts")
            assert re.search(r"checksums agree through frame \d+ \([1-9]\d* compared, 0 mismatched\)", match)
            served = read_stage(match, self.first)
            assert before["source"] == "disc" and served["source"] == "custom"
            peers.append({"splash_preload": before, "match_preload": served})
        assert setup_hashes[0] == setup_hashes[1] and peers[0] == peers[1]
        return {"base": BASE_ID, "agreed_before_preload": True, "mismatched": 0, "peers": peers}

    def direct(self):
        self.results["agreed"] = self.direct_pair("agreed")
        self.results["withdrawn"] = self.direct_pair("withdrawn", withdraw=True)

    def replay(self, absent=False):
        tag = sha256(self.first).hexdigest() + " " + NAME
        for name, external, metadata, contents, expected, extra in (
            ("modern", 65535, BASE + " " + tag, self.first, 0, ()),
            ("legacy", BASE_ID, tag, self.first, 0, ()),
            ("missing-dat", 65535, BASE + " " + tag, None, 5, ()),
            ("different-dat", 65535, BASE + " " + tag, self.second, 5, ()),
            ("malformed-metadata", 65535, BASE + " garbage", self.first, 5, ()),
            ("missing-metadata", 65535, None, self.first, 5, ()),
            ("vanilla", 65535, BASE + " " + tag, self.first, 5, ("--vanilla-only",)),
        ):
            if absent:
                if name not in ("modern", "legacy"):
                    continue
                expected = 5
            replay = write_slp(self.root / f"{name}.slp", external, PLAYERS, footer=replay_footer(metadata))
            log = self.run(name, stage=contents, expected=expected,
                           options=("--fast", "--replay", str(replay), "--state-digest", "frames.csv", *extra))
            if expected == 0:
                ordered(log, PUBLISH, f"replay: match starts, stage {BASE_ID}", TRACE + "lookup " + STAGE_PATH)
                self.results[name] = read_stage(log, self.first)
                assert self.results[name]["source"] == "custom"
                with (self.root / name / "frames.csv").open(encoding="ascii") as file:
                    next(file)  # Ignore the absolute retrace, which includes time in the menus.
                    match = [line.split(",", 1)[1] for line in file if line.rstrip().split(",")[-2] == "0000000E"]
                assert len(match) >= 30, "expected replayed frames in Debug VS"
                self.results[name]["state_sha256"] = sha256("".join(match).encode("ascii")).hexdigest()
            else:
                refusal = [line.split("replay: ", 1)[-1] for line in log.splitlines()
                           if "the match is not started" in line]
                assert len(refusal) == 1 and STAGE_PATH not in log and "replay: match starts" not in log, name
                if absent:
                    assert "This build does not include the stage content required by this replay." in refusal[0]
                self.results[name] = {"exit": expected, "reason": refusal[0]}
        assert self.results["modern"] == self.results["legacy"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("case", choices=("gallery", "stage", "sudden", "replay", "direct", "pages"))
    parser.add_argument("--absent", action="store_true", help="Expect both custom replay formats to refuse")
    parser.add_argument("--out", type=Path, default=Path.cwd() / "new-stage-baseline")
    parser.add_argument("--compare", type=Path, help="check the trace against a saved JSON baseline")
    args = parser.parse_args()
    found = require_disc(args.exe, prefer_build=True)
    if not found:
        return 77
    if args.case == "pages" and os.name != "nt" and sys.platform != "darwin":
        print("skipped: page pixel checks are enabled on Windows and macOS")
        return 77
    exe, iso, dll = map(Path, found)
    args.out.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix=f"{args.case}-", dir=args.out.resolve()))
    print(f"New Stages {args.case} artifacts in {root}", flush=True)
    fixture = Fixture(exe, iso.resolve(), dll, root)
    print(f"Game library SHA-256 {fixture.dll_hash}", flush=True)
    if args.absent:
        if args.case != "replay":
            parser.error("--absent is only supported for replay")
        fixture.replay(absent=True)
    else:
        getattr(fixture, args.case)()
    trace = root / "baseline.json"
    trace.write_bytes((json.dumps(fixture.results, indent=2, sort_keys=True) + "\n").encode("ascii"))
    if args.compare:
        assert trace.read_bytes() == args.compare.read_bytes(), f"baseline differs: {trace}"
    print(f"PASS: {args.case}, trace at {trace}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
