"""Shared disc check, environment, and client watch for game-tier fixtures."""
import os
import time
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR  # noqa: E402
from run_tests import shared_shader_dir, shared_sysgen_dir, worktree_ports  # noqa: E402

SKIP = 77
DLL = "melee_game.dll" if os.name == "nt" else "melee_game.so"
# Offline fixtures point the browser, lobby, and matchmaking at a closed port.
OFFLINE_STUBS = {
    "MELEE_TEST_MODS_SCOPE": "release",
    "MELEE_TEST_MOD_BROWSER_API": "http://127.0.0.1:1/api/public/v1",
    "MELEE_TEST_LOBBY_API": "http://127.0.0.1:1",
    "MELEE_TEST_MM_HOST": "127.0.0.1:1",
}


def disc_path():
    """An unset test disc may skip. A requested disc must exist."""
    iso = os.environ.get("MELEE_TEST_ISO", "")
    if not iso:
        print("skipped: MELEE_TEST_ISO is not set")
        return None
    if not Path(iso).is_file():
        raise SystemExit(
            f"MELEE_TEST_ISO is {iso}, which is not the disc. "
            "Point it at the NTSC 1.02 ISO, or unset it to skip disc tests. "
            "A wrong path is not a skip.")
    return Path(iso)


def require_disc(exe, *, prefer_build=False):
    """Return (resolved exe, ISO string, DLL) or None if a fixture is unset."""
    iso = disc_path()
    if iso is None:
        return None
    exe = Path(exe).resolve()
    dll_env = os.environ.get("MELEE_GAME_DLL")
    dll = Path(dll_env) if dll_env else exe.parent / DLL
    if prefer_build and not dll_env and ROOT / "build-host" in exe.parents:
        built = ROOT / "build-gcc" / DLL
        if built.is_file():
            dll = built
    if not dll.is_file():
        if dll_env:
            raise SystemExit(
                f"MELEE_GAME_DLL is {dll}, which is not a game library. "
                "Point it at melee_game.dll, or unset it to use the library beside the program. "
                "A wrong path is not a skip.")
        print(f"skipped: no game library at {dll} (copy it beside the program or set MELEE_GAME_DLL)")
        return None
    return exe, str(iso), dll.resolve()


def fresh_env(*prefixes, **values):
    """Process environment without PREFIXES (default MELEE_TEST_*), then VALUES."""
    drop = prefixes or ("MELEE_TEST_",)
    env = {key: value for key, value in os.environ.items() if not key.startswith(drop)}
    env.update(values)
    return env


def port_base(offset=0):
    return int(os.environ.get("MU_TEST_BASE_PORT") or worktree_ports() or 41300) + offset


def watch_client(game, visible_windows, probe=None, started=None):
    """Wait out a hidden client. The deadline starts at STARTED (default: now). Returns
    (code, still running or timed out, visible window titles, seconds, wall time before stop)."""
    started = time.monotonic() if started is None else started
    windows = set()
    proc = game.process
    while proc.poll() is None and time.monotonic() - started < game.timeout:
        windows.update(visible_windows(proc.pid))
        if probe:
            probe()
        time.sleep(0.05)
    alive = proc.poll() is None
    ended = time.time()
    if alive:
        proc.kill()  # this script's own child, by its handle
        code = game.wait()
    else:
        code = game.wait()
        alive = game.timed_out
    return code, alive, sorted(windows), time.monotonic() - started, ended
