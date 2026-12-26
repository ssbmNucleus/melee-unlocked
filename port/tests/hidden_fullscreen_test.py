"""Poll the native game HWND before and after a settings-file reload."""
import ctypes
from ctypes import wintypes
import os
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, launch_agent  # noqa: E402
from game_launch import require_disc
from run_tests import shared_shader_dir, shared_sysgen_dir  # noqa: E402
SKIP = 77


def check_window(proc, settings, log):
    user32 = ctypes.WinDLL("user32", use_last_error=True)
    enum_callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.EnumWindows.argtypes = (enum_callback, wintypes.LPARAM)
    user32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
    user32.GetClassNameW.argtypes = (wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
    user32.IsWindowVisible.argtypes = (wintypes.HWND,)
    user32.GetForegroundWindow.restype = wintypes.HWND
    user32.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)

    game = None
    visible = []

    @enum_callback
    def inspect(hwnd, _):
        nonlocal game
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == proc.pid:
            name = ctypes.create_unicode_buffer(64)
            user32.GetClassNameW(hwnd, name, len(name))
            if name.value == "MeleePortWindow":
                game = hwnd
            if user32.IsWindowVisible(hwnd) or user32.GetForegroundWindow() == hwnd:
                visible.append(name.value)
        return True

    def poll():
        assert proc.poll() is None, log.read_text(errors="replace")[-3000:]
        ctypes.set_last_error(0)
        assert user32.EnumWindows(inspect, 0) or ctypes.get_last_error() == 0
        assert not visible, f"game window became visible or took focus: {visible}"

    deadline = time.monotonic() + 45 * COVERAGE_TIMEOUT_FACTOR
    while game is None or "startup: starting the game" not in log.read_text(errors="replace"):
        poll()
        assert time.monotonic() < deadline, "the game did not create a window and start"
        time.sleep(0.01)
    started = time.monotonic()
    reloaded = False
    while time.monotonic() - started < 10:
        poll()
        if not reloaded and time.monotonic() - started >= 5:
            # Replace atomically, like the settings window. Music stays muted during the run.
            replacement = settings.with_suffix(".new")
            replacement.write_text("fullscreen 0\nexclusivefullscreen 0\nvolume 0\nmusic 1\nmusic_muted 1\n",
                                   encoding="ascii")
            try:
                replacement.replace(settings)
            except PermissionError:
                time.sleep(0.01)
                continue
            reloaded = True
            # Send display and fullscreen events only to the window this test started.
            assert user32.PostMessageW(game, 0x007E, 32, 1920 | (1080 << 16))  # WM_DISPLAYCHANGE
            assert user32.PostMessageW(game, 0x0100, 0x7A, 1)  # WM_KEYDOWN, F11
        time.sleep(0.01)
    output = log.read_text(errors="replace")
    assert "settings: live audio applied volume=0 music=1 music_muted=1" in output, output[-3000:]
    assert "the desktop display mode changed to 1920x1080" in output
    assert "exclusive fullscreen requested" not in output and "d3d12: exclusive fullscreen" not in output
    assert user32.PostMessageW(game, 0x0010, 0, 0)  # WM_CLOSE
    assert proc.wait(timeout=15 * COVERAGE_TIMEOUT_FACTOR) == 0


def main(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    if os.name != "nt":
        return SKIP
    exe, iso, dll = found
    with tempfile.TemporaryDirectory(prefix="mu_hidden_fullscreen_") as temp:
        run = Path(temp)
        settings, log = run / "settings.ini", run / "port.log"
        settings.write_text("fullscreen 0\nvolume 0\nmusic 0\nmusic_muted 1\n", encoding="ascii")
        sysgen = shared_sysgen_dir(run / "sysgen")
        shaders = shared_shader_dir(run / "shaders")
        extra = ["--load-settings", "--pc-settings", "--sys-dir", str(ROOT / "port/slippi_sys"),
                 "--sysgen-data-dir", str(sysgen), "--shader-cache", str(shaders),
                 "--card-dir", str(run / "Card"), "--replay-dir", str(run / "Replays"), "--fighters-dir", "none"]
        env = dict(os.environ, MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll))
        with launch_agent(exe, iso, run, timeout=75, cwd=exe.parent, env=env, extra=extra,
                          user_dir="User", settings_path="settings.ini") as game:
            check_window(game.process, settings, log)
            assert game.wait() == 0 and not game.timed_out
    print("IsWindowVisible stayed false for 10 s, including settings reload and display change.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
