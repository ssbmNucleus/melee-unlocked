"""Fighters is hidden by default, even with installed fighters. With modsfighters 1, a new folder
takes an install (then Manage and character select have the fighter), and a launch without one
(--fighters-dir none) offers no Fighters list at all. Started with no --fighters-dir (the program on
its own), the install goes beside the game library."""
# SPDX-License-Identifier: GPL-2.0-or-later
from collections import Counter
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import threading
import zipfile

from data_fighter_online_test import NAME, fixture
from game_launch import OFFLINE_STUBS, ROOT, SKIP, fresh_env, require_disc, shared_sysgen_dir
from menu_archive_behavior_test import MODS, pads
import game_pace
from agent_launch import launch_agent

POST = 301
CATEGORIES = ["Characters", "Stages", "Particles", "Fighters"]   # with modsfighters 1
ROW = CATEGORIES.index("Fighters")
# Mods, Browse, Fighters.
OPEN = MODS + [(680, "A"), *[(760 + 40 * i, "DD") for i in range(ROW)], (920, "A")]
# Down from Search to the post, its viewer, install; back to Mods; Manage, Fighters, Z twice (off, on);
# back to the main menu, VS Mode, Melee: character select.
TAKE = OPEN + [(1100, "DD"), (1240, "A"), (1400, "A")]
MANAGE = [(1880, "B"), (1960, "B"), (2040, "DD"), (2100, "A"),
          *[(2180 + 40 * i, "DD") for i in range(ROW)], (2340, "A")]
SELECT = [(2760, "B"), (2840, "B"), (2920, "B"), (3080, "DU"), (3160, "A"), (3250, "A")]
INSTALL = TAKE + [(1800, "B")] + MANAGE + [(2520, "Z"), (2640, "Z")] + SELECT


@contextmanager
def site(package):
    requests = Counter()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            path = self.path.partition("?")[0]
            requests[path] += 1
            origin = f"http://127.0.0.1:{self.server.server_port}"
            status, body = 404, b""
            if path == "/api/public/v1/fighters":
                facts = {"format": "json", "root": "", "name": "pichu", "donor": "Pichu", "costumes": 1,
                         "own_code_file": False, "functions_outside": 0, "moves_outside": 0,
                         "own_move_table": False, "items": 0, "code_folder": False, "checker": 1,
                         "zip_sha256": sha256(package).hexdigest(), "zip_size": len(package)}
                post = {"id": POST, "title": NAME, "creator": "Fixture", "author": "Fixture", "description": "",
                        "download_count": 1, "download_url": f"{origin}/files/{POST}", "fighter": facts}
                status, body = 200, json.dumps({"data": [post], "total": 1}).encode()
            elif path == f"/files/{POST}":
                status, body = 200, package
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body)
            except OSError:
                pass  # A timed-out game closes its own request.

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/api/public/v1", requests
        finally:
            server.shutdown()
            worker.join()


def package(iso, work):
    folder = fixture(iso, work)
    data = io.BytesIO()
    with zipfile.ZipFile(data, "w", zipfile.ZIP_DEFLATED) as archive:
        for file in sorted(folder.iterdir()):
            archive.write(file, f"{folder.name}/{file.name}")
    return data.getvalue()


def play(exe, iso, dll, play_root, url, steps, frames, fighters, *, enabled=True):
    """One launch with the folders the app gives its built-in game (play/launch.py build_command):
    the shared settings file in Play's folder, everything else under data/retail, started there."""
    data = play_root / "data" / "retail"
    data.mkdir(parents=True)
    script = play_root / "pad.txt"
    script.write_text(pads(steps), encoding="ascii")
    scale = game_pace.time_scale()
    # Use the release settings path even in hidden runs. Leave a new player's file absent.
    if enabled:
        (play_root / "port-settings.ini").write_text("modsfighters 1\n", encoding="ascii")
    env = fresh_env("MELEE_TEST_", "MELEE_TRACE_", "SLIPPI_", MELEE_GAME_DLL=str(dll.resolve()),
                    MELEE_NO_GC_ADAPTER="1", **dict(OFFLINE_STUBS, MELEE_TEST_MOD_BROWSER_API=url))
    extra = ["--load-settings", "--headless", "--script", str(script), "--frames", str(frames),
             "--time-base", "1", "--rng-seed", "1", "--sysgen-data-dir", str(shared_sysgen_dir(play_root / "sysgen")),
             "--card-dir", str(data / "User" / "GC" / "CardA"), "--replay-dir", str(data / "Replays"),
             *(["--fighters-dir", str(fighters)] if fighters else []), "--no-remember-iso"]
    with launch_agent(exe, iso, play_root, timeout=120, env=game_pace.scaled_env(env, scale), cwd=data,
                      sys_dir=ROOT / "port/slippi_sys", user_dir="data/retail/User/Slippi",
                      settings_path="port-settings.ini", log_name="data/retail/melee_port.log", extra=extra) as game:
        status = game.wait()
        assert not game.timed_out and status == 0, (status, play_root)
    log = (data / "melee_port.log").read_text(encoding="utf-8", errors="replace")
    game_pace.check_pace(log, scale, frames, play_root.name)
    print("\n".join(line for line in log.splitlines() if "mods menu:" in line or "roster" in line or "scene: major" in line), flush=True)
    return log


def check(exe, iso, dll, root):
    archive = package(iso, root / "package")
    with site(archive) as (url, requests):
        # The app's game with a fighters folder of its own that nothing has made yet.
        fighters = root / "play" / "data" / "retail" / "fighters"
        log = play(exe, iso, dll, root / "play", url, INSTALL, 3700, fighters)
        on = re.search(r"mods menu: categories: (.+?) on\b", log)[1].split(", ")
        assert on[:len(CATEGORIES)] == CATEGORIES and "off in this launch" not in log, on
        assert "mods menu: Browse, Fighters" in log and requests[f"/files/{POST}"] == 1, requests
        assert f"mods menu: install fighter of mod {POST}: installed" in log, "the install failed"
        folder, = (path for path in fighters.iterdir() if path.is_dir())
        assert (folder / "fighter.json").is_file() and (folder / "nucleus.json").is_file(), folder
        # Manage lists it: Z turns the row's fighter off, then on again.
        at = log.index("mods menu: Manage, Fighters")
        off = log.index(f"mods menu: fighter {folder.name} disabled", at)
        log.index(f"mods menu: fighter {folder.name} enabled", off)
        # Character select has it on the grid.
        assert f"roster: {NAME} (fighters\\{folder.name})" in log, "the roster did not take the fighter"
        log.index("[roster] character select: 1 installed fighters' icons on the grid", off)
        log.index("scene: major 02 minor 00", off)

        # Same folder, default settings. The same inputs must open the next category, even in
        # Browse (a dimmed placeholder would block A), and reach character select without a grid.
        before = requests["/api/public/v1/fighters"]
        log = play(exe, iso, dll, root / "default", url, OPEN + MANAGE + SELECT, 3700, fighters, enabled=False)
        assert "Fighters" not in re.search(r"mods menu: categories: (.+?) on\b", log)[1]
        next_row = on[(ROW + 1) % len(on)]
        for mode in ("Browse", "Manage"):
            assert f"mods menu: {mode}, {next_row}" in log and f"mods menu: {mode}, Fighters" not in log
        assert "scene: major 02 minor 00" in log and "installed fighters' icons on the grid" not in log
        assert f"roster: {NAME}" not in log and requests["/api/public/v1/fighters"] == before
        assert (folder / "fighter.json").is_file() and (folder / "nucleus.json").is_file(), folder

        # Even with the switch on, a launch without a fighters folder offers no Fighters list.
        log = play(exe, iso, dll, root / "none", url, OPEN, 1100, "none")
        on = re.search(r"mods menu: categories: (.+?) on\b", log)[1].split(", ")
        assert "Fighters" not in on and "; Fighters off in this launch" in log, on
        assert "mods menu: Browse, Fighters" not in log, "Fighters opened in a launch that can install none"
        assert requests["/api/public/v1/fighters"] == before, requests

        # The program on its own, with no --fighters-dir: "fighters" beside the game library, made on demand.
        own = root / "own" / "game"
        own.mkdir(parents=True)
        for file in dll.parent.glob(dll.stem + ".*"):
            if file.suffix in (dll.suffix, ".snapexcl", ".syms"):
                shutil.copy2(file, own)
        log = play(exe, iso, own / dll.name, root / "own", url, TAKE, 1800, None)
        assert f"mods menu: install fighter of mod {POST}: installed" in log, "the install failed"
        folder, = (path for path in (own / "fighters").iterdir() if path.is_dir())
        assert (folder / "fighter.json").is_file(), folder


def main():
    install = require_disc(sys.argv[1])
    if install is None:
        return SKIP
    if len(sys.argv) > 2:
        check(*install, Path(sys.argv[2]).resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="mu_fighter_install_") as work:
            check(*install, Path(work))
    return 0


if __name__ == "__main__":
    sys.exit(main())
