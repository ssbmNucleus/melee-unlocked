"""melee_source --print-info and the other one-shot modes, run the way a launcher or a script runs them.

    python port/tests/print_info_test.py <path to melee_source.exe or melee_port.exe>

Each mode runs with stdin closed and its output on a pipe, and must end by itself within 20 seconds
without showing a window and without writing a crash report: a message box nobody is there to answer
(a crash box over a bad option once waited on the owner's screen) keeps the process alive, so a
process still running at the limit is a failure (this script ends it, by its own handle). On Windows
the visible top-level windows of the process are also checked while it runs.

--print-info must print one JSON object and exit 0. With the game library beside the program (an
install, or a build folder the library was copied to) the plugin fields must have been read from it;
without it they are null and game_library_error says why. A damaged library beside a linked copy of
the program (cut short, its header only, a damaged ABI id, a fighter list that is not names or not
ended) still gives one object of strict UTF-8 JSON, the plugin fields null and the reason in
game_library_error. The other modes are --version, --help and -h, a skin catalog command
(--cosmetic-status, against a settings file of its own), three bad command lines with --no-dialogs
(an unknown option, an option missing its value, no disc), which must exit 2, and a disc that is not
there, which must exit 1."""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from game_launch import COVERAGE_TIMEOUT_FACTOR

LIMIT = 20.0 * COVERAGE_TIMEOUT_FACTOR
BOOLEANS = ("cpu_supported", "fighters_dir", "no_crash_dialog", "no_dialogs", "replay_speed",
            "replay_start", "replay_end", "record_video")
CRASH_FILES = ("melee_port_crash.txt", "melee_port_crash.dmp")


def visible_windows(pid):
    """Titles of the visible top-level windows that belong to the process (Windows only)."""
    if os.name != "nt":
        return []
    import ctypes
    from ctypes import wintypes
    user32 = ctypes.windll.user32
    found = []
    proc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def each(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            title = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(hwnd, title, 256)
            found.append(title.value or "(untitled)")
        return True

    user32.EnumWindows(proc(each), 0)
    return found


def crash_stamps(folder):
    return {name: (folder / name).stat().st_mtime_ns if (folder / name).is_file() else None for name in CRASH_FILES}


def run(exe, args, env, folder=None, strict=False):
    """Runs one mode; fails if it is alive after LIMIT seconds, showed a window or wrote a crash report.
    strict: its output must be UTF-8 (else UnicodeDecodeError)."""
    folder = folder if folder is not None else exe.parent
    before = crash_stamps(folder)
    started = time.monotonic()
    proc = subprocess.Popen([str(exe)] + list(args), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, cwd=str(folder), env=env)
    output = {}

    def drain(name, stream):
        output[name] = stream.read()

    readers = [threading.Thread(target=drain, args=("stdout", proc.stdout), daemon=True),
               threading.Thread(target=drain, args=("stderr", proc.stderr), daemon=True)]
    for reader in readers:
        reader.start()
    windows = set()
    while proc.poll() is None and time.monotonic() - started < LIMIT:
        windows.update(visible_windows(proc.pid))
        time.sleep(0.05)
    alive = proc.poll() is None
    if alive:
        windows.update(visible_windows(proc.pid))
        proc.kill()   # this script's own child, by its handle
        proc.wait()
    for reader in readers:
        reader.join(5 * COVERAGE_TIMEOUT_FACTOR)
    took = time.monotonic() - started
    label = " ".join(args)
    assert not alive, (f"{label}: still running after {LIMIT:.0f} s (ended it, pid {proc.pid})", sorted(windows))
    assert not windows, (f"{label}: showed a window", sorted(windows))
    assert crash_stamps(folder) == before, (f"{label}: wrote a crash report", output.get("stderr", b"")[:400])
    return proc.returncode, output.get("stdout", b"").decode("utf-8", "strict" if strict else "replace"), \
        output.get("stderr", b"").decode("utf-8", "replace"), took


def check_info(exe, text):
    lines = [line for line in text.splitlines() if line.strip()]
    assert len(lines) == 1, ("one line of output expected", text[:400])
    info = json.loads(lines[0])
    assert isinstance(info, dict), info
    assert "error" not in info, info
    for key in ("version", "engine", "cpu_baseline", "game_library", "plugin_format", "plugin_abi",
                "linked_fighters", "game_library_error", "fighters_folder") + BOOLEANS:
        assert key in info, ("missing", key, info)
    assert isinstance(info["version"], str) and info["version"], info
    # The name programs read (product_identity.h kToken: it stays "Nucleus" whatever players are shown;
    # the SSBM Nucleus desktop app reads this answer), and the project it is built from.
    assert info.get("product") == "Nucleus" and info.get("upstream") == "Melee Unlocked", info
    assert info["engine"] in ("source", "recomp"), info
    assert info["cpu_baseline"] in ("AVX2", "SSE2"), info
    for key in BOOLEANS:
        assert isinstance(info[key], bool), (key, info)
    assert info["no_crash_dialog"] and info["no_dialogs"], info
    assert info["replay_speed"] and info["replay_start"] and info["replay_end"], info
    assert info["record_video"] == (os.name == "nt"), info
    assert "no_remember_iso" not in info, info   # the game writes no launcher.ini any more
    # NUCLEUS_PUBLIC_BUILD (port/runtime/host/public_build.h): the program's, and the library's export
    # (null when no library could be read). windows-build/client_release.py packages only true and true.
    assert isinstance(info.get("public_build"), bool), info
    assert info.get("game_public_build", "missing") in (True, False, None), info
    if info["engine"] == "source" and (os.name == "nt" or sys.platform == "linux"):
        assert info["fighters_dir"], info
        libraries = ("melee_game.dll", "melee_game_compat.dll") if os.name == "nt" else (
            "melee_game.so", "melee_game_compat.so")
        assert info["game_library"] in libraries, info
        assert info["fighters_folder"] == str(exe.parent / "fighters"), (info["fighters_folder"], exe.parent)
        if (exe.parent / info["game_library"]).is_file():
            assert isinstance(info["plugin_format"], int) and info["plugin_format"] > 0, info
            assert re.fullmatch(r"[0-9a-f]{32}", info["plugin_abi"] or ""), info
            assert isinstance(info["linked_fighters"], list), info
            assert all(isinstance(name, str) and name for name in info["linked_fighters"]), info
            assert isinstance(info["game_public_build"], bool), info
            assert info["game_library_error"] is None, info
        else:
            assert info["plugin_format"] is None and info["plugin_abi"] is None, info
            assert info["linked_fighters"] is None, info
            assert info["game_public_build"] is None, info
            assert isinstance(info["game_library_error"], str) and info["game_library_error"], info
    else:
        assert info["game_library"] is None and info["plugin_format"] is None, info
        assert info["fighters_folder"] is None and info["plugin_abi"] is None, info
        assert info["linked_fighters"] is None and info["game_public_build"] is None, info
        assert info["game_library_error"] is None, info
    return info, lines[0]


def check_damaged_libraries(exe, env, info):
    """--print-info beside a damaged game library: one valid JSON object, the plugin fields null, the reason
    in game_library_error. The program is linked (or copied) into a folder of its own with the libraries it
    loads, and a changed copy of the game library is put beside it."""
    library = exe.parent / (info["game_library"] or "")
    if info["game_library"] is None or not library.is_file() or info["plugin_abi"] is None:
        print("damaged game library: skipped (no game library beside the program)")
        return
    data = library.read_bytes()
    # mu_fighter_plugin_info (sourceport/game/mexft/mexft_plugins.c): size, format, abi[36], linked[512].
    head = struct.pack("<II", 4 + 4 + 36 + 512, info["plugin_format"]) + info["plugin_abi"].encode() + b"\0"
    at = data.find(head)
    assert at >= 0 and data.find(head, at + 1) < 0, ("the fighter plugin information once in", library)
    abi_at, linked_at = at + 8, at + 8 + 36

    def patched(offset, chunk):
        return data[:offset] + chunk + data[offset + len(chunk):]

    variants = [
        ("cut short", data[:len(data) // 3]),
        ("its header only", data[:64]),
        ("a damaged ABI id", patched(abi_at, b'\xff\xfe"\\\n\x01' + b"0" * 30)),
        ("a nonhexadecimal final ABI digit", patched(abi_at + 31, b"g")),
        ("a non-NUL ABI terminator", patched(abi_at + 32, b"0\0")),
        ("a fighter list that is not names", patched(linked_at, b'\xc3(,"bad\x7f\0')),
        ("a fighter list that is not ended", patched(linked_at, b"a" * 512)),
        ("an unterminated list of valid fighter names", patched(linked_at, (b"a" * 120 + b",") * 4 + b"b" * 28)),
    ]
    with tempfile.TemporaryDirectory(prefix="print_info_damaged_", dir=exe.parent) as folder:
        folder = Path(folder)
        beside = [exe] + ([p for p in exe.parent.iterdir() if p.suffix.lower() == ".dll" and p.name != library.name]
                          if os.name == "nt" else [])
        for source in beside:
            try:
                os.link(source, folder / source.name)
            except OSError:
                shutil.copy2(source, folder / source.name)
        if (exe.parent / "lib").is_dir():
            os.symlink(exe.parent / "lib", folder / "lib", target_is_directory=True)
        copy = folder / exe.name
        for label, content in variants:
            (folder / library.name).write_bytes(content)
            code, out, err, took = run(copy, ["--print-info"], env, folder, strict=True)
            assert code == 0, (label, "exit code", code, out[:400], err[:400])
            lines = [line for line in out.splitlines() if line.strip()]
            assert len(lines) == 1, (label, out[:400])
            damaged = json.loads(lines[0])
            assert damaged["game_library"] == info["game_library"], (label, damaged)
            for key in ("plugin_format", "plugin_abi", "linked_fighters"):
                assert damaged[key] is None, (label, key, damaged)
            assert isinstance(damaged["game_library_error"], str) and damaged["game_library_error"], (label, damaged)
            print(f"--print-info beside a library with {label}: exit 0 in {took:.2f} s, "
                  f"game_library_error: {damaged['game_library_error']}")


def check(exe):
    exe = Path(exe).resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("MELEE_TEST_")}
    env["MELEE_NO_GC_ADAPTER"] = "1"   # never take the adapter from a game the player is running
    env["MELEE_AGENT_COPY"] = "1"
    with tempfile.TemporaryDirectory(prefix="mu_print_info_") as scratch:
        scratch = Path(scratch)
        # Settings of its own: Discord off (on by default), and the skin catalog beside it.
        settings = scratch / "settings.ini"
        settings.write_text("discordon 0\n", encoding="ascii")
        own = ["--settings-path", str(settings), "--log-file", str(scratch / "run.log"),
               "--user-dir", str(scratch / "user")]

        code, out, err, took = run(exe, ["--print-info"], env, strict=True)
        assert code == 0, ("--print-info exit code", code, err[:400])
        info, line = check_info(exe, out)
        print(f"--print-info ok in {took:.2f} s: {line}")
        check_damaged_libraries(exe, env, info)

        if os.name == "nt" and info["public_build"]:   # a public build reads no test hook: the usual answer
            code, out, err, took = run(exe, ["--print-info"], dict(env, MELEE_TEST_PRINT_INFO_FAULT="1"))
            assert code == 0, ("--print-info, public build, fault hook set", code, out[:400], err[:400])
            check_info(exe, out)
            print(f"--print-info, public build: the fault hook is ignored ({took:.2f} s)")
        elif os.name == "nt":   # a fault while it is put together: {"error": ...}, exit 1, still no window
            code, out, err, took = run(exe, ["--print-info"], dict(env, MELEE_TEST_PRINT_INFO_FAULT="1"))
            lines = [line for line in out.splitlines() if line.strip()]
            assert code == 1 and len(lines) == 1, ("--print-info after a fault", code, out[:400], err[:400])
            error = json.loads(lines[0])
            assert isinstance(error.get("error"), str) and error["error"], error
            print(f"--print-info with a fault: exit 1 in {took:.2f} s: {lines[0]}")

        # Answered before anything else reads the command line: a disc that is not there is never opened.
        code, out, err, took = run(exe, ["--iso", str(scratch / "no-such.iso"), "--print-info"], env)
        assert code == 0, ("--print-info after --iso, exit code", code, err[:400])
        check_info(exe, out)
        print(f"--iso ... --print-info ok in {took:.2f} s")

        cases = [
            (["--version"], 0, lambda out: info["version"] in out.splitlines()),
            (["--help"], 0, lambda out: out.startswith("Nucleus Unlocked ") and "Exit codes" in out and "--no-dialogs" in out),
            (["-h"], 0, lambda out: "Exit codes" in out),
            (["--cosmetic-status"] + own, 0, lambda out: re.search(r"^profile (enabled|disabled)", out, re.M)),
            (["--no-dialogs"] + own + ["--no-such-option"], 2, None),
            (["--no-dialogs"] + own + ["--frames"], 2, None),
            (["--no-dialogs"] + own, 2, None),   # no disc named
            (["--no-dialogs"] + own + ["--iso", str(scratch / "no-such.iso")], 1, None),
        ]
        for args, expected, output_ok in cases:
            code, out, err, took = run(exe, args, env)
            label = " ".join(a for a in args if a not in own)
            assert code == expected, (label, "exit code", code, "expected", expected, err[:400], out[:400])
            assert output_ok is None or output_ok(out), (label, "output", out[:400])
            print(f"{label}: exit {code} in {took:.2f} s, no window")


def check_cli_catalog(help_text, public, squad, texture_packs):
    literals = r'"(--[a-z][a-z0-9-]*)"'
    comparison = re.compile(r'(?:==|!=)\s*' + literals + r'|strcmp\([^,]+,\s*' + literals + r'\)')
    chains = re.compile(r'[^;\n{}]*?(?:==|!=)\s*' + literals + r'(?:[^;{}]*?\|\|[^;{}]*?(?:==|!=)\s*' + literals + r'){3,}')
    root = Path(__file__).resolve().parents[1]
    paths = [*(root / "app").glob("*.*"), root / "runtime/gx/settings_interface.cpp",
             root / "runtime/host/gameplay_policy.h", root / "mac/full_launch.h"]
    spec = (root / "runtime/host/cli_options.inc").read_text(encoding="utf-8")
    entries = re.findall(r'^MU_CLI\((\w+), "(-{1,2}[\w-]+)", \w+, ([^,]+),', spec, re.M)
    active = {"All": True, "Win32": os.name == "nt",
              "TexturePacks": texture_packs, "Squad": squad}
    expected = [name for avail, name, traits in entries if active[avail] and not (public and "kTestOnly" in traits)]
    shown = re.findall(r"^  (-{1,2}[\w-]+)(?=[ \[\r\n]|$)", help_text, re.M)
    assert shown == expected, ("catalog vs help", sorted(set(expected) ^ set(shown)))
    assert len(shown) == len(set(shown))
    known_flags = {name for _, name, _ in entries}
    for path in paths:
        if path.suffix not in {".h", ".hpp", ".cpp"} or path.name == "main_source.cpp":
            continue
        source = re.sub(r"//[^\n]*|/\*.*?\*/", "", path.read_text(encoding="utf-8"), flags=re.S)
        unknown = {a or b for a, b in comparison.findall(source)} - known_flags - {"--move-standalone-data"}
        assert not unknown, f"{path.name}: unknown flags {sorted(unknown)}"
        if path.name != "disc_memory.h":
            for block in re.findall(r"\{[^{};]{0,2000}\}", source):
                assert len(set(re.findall(literals, block))) <= 3, f"{path.name}: stray flag list {block}"
            assert not chains.search(source), f"{path.name}: stray flag comparison chain"


def check_cli(exe, squad, texture_packs=True):
    exe = Path(exe).resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("MELEE_TEST_")}
    env.update(MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1")
    with tempfile.TemporaryDirectory(prefix="cli_options_", dir=exe.parent) as folder:
        scratch = Path(folder)
        settings = scratch / "settings.ini"
        settings.write_text("discordon 0\n", encoding="ascii")
        script = scratch / "input.txt"
        script.write_text("1 A\n", encoding="ascii")
        own = ["--settings-path", str(settings), "--log-file", str(scratch / "run.log"),
               "--user-dir", str(scratch / "user")]
        missing = str(scratch / "missing")
        checked = set()

        def verify(args, want, *, stdout="", stderr=""):
            code, out, err, _ = run(exe, args, env, scratch)
            assert code == want, (args, code, want, out[:200], err[:400])
            assert stdout in out and stderr in err, (args, out[:200], err[:400])
            checked.update(a.split("=", 1)[0] for a in args if re.match(r"^--?[a-z]", a))
            return out

        help_text = verify(["--help"], 0, stdout="Nucleus Unlocked ")
        assert verify(["-h"], 0) == help_text
        published = re.findall(r"^  (-{1,2}[\w-]+)(?=[ \[])", help_text, re.MULTILINE)
        assert len(published) == len(set(published)), published
        assert "Exit codes" in help_text
        info, _ = check_info(exe, verify(["--print-info"], 0))
        public = info["public_build"]
        check_cli_catalog(help_text, public, squad, texture_packs)
        test_only = [["--allow-matchmaking"], ["--local-peer", "0:44203:127.0.0.1:44204"], ["--test-stage", "31"],
                     ["--online-test", "direct"], ["--boot-match"]] + ([["--squad-test-invalid-lineup"]] if squad else [])
        if public:
            for option in test_only:
                assert option[0] not in published, (option[0], "in a public build's --help")
                verify(own + ["--no-dialogs", "--hidden"] + option + ["--list-audio-devices"], 2,
                       stderr=f"{option[0]} is a test option")
        assert verify(["--version"], 0).strip()
        verify(["--prewarm-only", "--invalid"], 64, stdout="Usage: melee_source")
        if os.name == "nt":
            assert json.loads(verify(own + ["--list-plugins", "--fighters-dir", "none"], 0))["ok"]
            verify(own + ["--approve-plugin", missing + ".mufighter"], 1, stdout='"action":"approve"')
            verify(own + ["--revoke-plugin", "not-a-hash"], 2, stdout='"action":"revoke"')
        settings_args = ["--no-dialogs", "--settings-path", str(settings)]
        assert json.loads(verify(settings_args + ["--settings-interface", "describe"], 0))["version"] == 1
        verify(settings_args + ["--settings-interface", "unknown"], 2, stderr="describe|apply")

        # The final audio-list command is a successful parse sentinel. It stops before opening
        # a disc, window, or online session, even when an earlier option requests one.
        def parse(args):
            verify(own + ["--no-dialogs", "--hidden"] + args + ["--list-audio-devices"], 0)

        texture_flags = ["--custom-textures"] if texture_packs else []
        parse([
            "--iso", missing, "-e", missing, "--no-remember-iso",
            "--frames", "30", "--fast", "--headless", "--threaded-renderer", "--fps", "monitor",
            "--frame-mode", "authored-interpolate", "--scale", "auto", "--window", "640x480",
            "--aspect", "native", "--fullscreen", "--backend", "vk", "--vulkan-legacy-sdr",
            "--vsync", "--flicker-scan", "--pin-phase", "0.5",
            "--frame-times", missing, "--capture", missing, "--capture-frame", "1",
            "--capture-every", "2", "--capture-burst", "3", "--capture-sim-frame", "4",
            "--record-frame", "1:" + missing,
            "--dump", missing, "--dump-frame", "1", "--shader-cache", missing, "--widescreen",
            *texture_flags,
            "--border", "sharp:" + missing, "--ssaa", "2", "--msaa", "4",
            "--anisotropy", "8",
        ])
        parse([
            "--settings-window", "--settings-tab", "audio", "--settings-standby", "1", "--load-settings",
            "--pc-settings", "--no-crash-dialog", "--volume", "0", "--music", "50", "--no-music",
            "--music-volume", "40", "--audio-dump", missing, "--sys-dir", missing, "--sysgen-data-dir", missing,
            "--replay-dir", missing, "--replay-month-folders", "--compress-replays", "--replay", missing + ".slp",
            "--replay-speed", "0.2",
            "-i", missing, "-b", "--trace", missing, "--as-experienced", "--card-dir", missing,
            "--card-self-test", missing, "--fighters-dir", "none", "--vanilla-game",
            "--import-cosmetic", missing,
            "--select-cosmetic", "id", "--deselect-cosmetic", "slot",
            "--enable-project-effects", "--restore-vanilla-cosmetics", "--cosmetic-status",
            "--check-effect", missing, "--check-effects", missing, "--csv", missing + ".csv",
        ])
        # The same order as always in the default build; a public build parses the rest without them.
        allow, peer, stage, online = ([], [], [], []) if public else test_only[:4]
        parse([
            "--pal-stock-icons", "--language", "japanese", "--no-screen-shake", "--gecko-codes", missing,
            "--cpu-training", "0", "--auto-lcancel", "--input-delay", "1", "--offline-delay", "9",
            "--lcancel-indicator", "--lcancel-log", missing, *allow, "--online-delay", "2",
            "--resume", "--resume", "online", "--user-dir", missing, "--lobby-direct", "TEST#123",
            "--lobby-character", "4", "--chat", "direct", "--netplay-port", "44203",
            *peer, *stage, "--record-native",
            "--slippi-menus", "off", *online,
        ] + (["--squad-test-invalid-lineup"] if squad and not public else []))
        parse([
            "--p2p-port", "44205", "--p2p-peer", "127.0.0.1:44206", "--p2p-slot", "0", "--p2p-chars", "1:2",
            "--p2p-stage", "31", "--p2p-seed", "1234", "--p2p-delay", "2", "--p2p-identity", missing,
            "--p2p-expect", "1" * 64, "--p2p-result", missing, "--p2p-names", "P1:P2",
            "--p2p-connect-seconds", "2", "--p2p-games", "3", "--script", str(script), "--match", "31:1:2",
            "--time-base", "1", "--rng-seed", "0", "--state-trace", missing, "--state-digest", missing,
            "--input-log", missing, "--trace-calls", "--quiet",
            "--profile", "--profile-render", "--lag-test",
        ])
        parse(["--vanilla-only"])
        parse(["--replay-start", "-123", "--replay-end", "0"])
        parse(["--record-video", missing, "--record-fps", "60",
               "--record-schedule", missing, "--record-size", "960x720"])
        if not public:
            verify(own + ["--hidden", "--no-dialogs", "--volume", "0", "--no-music",
                          *peer, "--test-stage", "33", "--iso", missing], 2, stderr="--test-stage requires")
            match = ["--match", "31:11:13/c7"]
            input_script = ["--script", str(script)]
            boot = ["--boot-match", *match, *input_script]
            parse(boot)
            unattended = ["--hidden", "--no-dialogs", "--volume", "0", "--no-music"]
            requires = "--boot-match requires --match and a loaded --script"
            for mode in ([], ["--headless"]):
                verify(own + unattended + mode + ["--boot-match", *match], 2, stderr=requires)
            verify(own + unattended + ["--boot-match", *input_script], 2, stderr=requires)
            verify(own + unattended + ["--boot-match", *match, "--script", missing], 1,
                   stderr="cannot load input script")
            for mode in (["--online-test", "direct"], ["--local-peer", "0:44203:127.0.0.1:44204"],
                         ["--lobby-direct", "TEST#123"], ["--resume", "online"], ["--allow-matchmaking"],
                         ["--p2p-port", "44205", "--p2p-peer", "127.0.0.1:44206"],
                         ["--replay", missing + ".slp"]):
                verify(own + unattended + boot + mode, 2, stderr="requires offline VS")
        assert set(published) <= checked, ("options without a parser test", sorted(set(published) - checked))
        hidden = {option[0] for option in test_only} if public else set()
        assert checked - set(published) == {"--invalid"} | hidden, ("options missing from help", sorted(checked - set(published)))

        # Check argument boundaries, short aliases, and errors using real startup behavior.
        verify(own + ["--hidden", "-e", missing], 1, stderr="cannot open ISO")
        verify(own + ["--hidden", "--iso", "--fast"], 1, stderr="cannot open ISO --fast")
        for speed in ("0.1", "0.123", "1"):
            verify(own + ["--hidden", "--replay-speed", speed, "--iso", missing], 1, stderr="cannot open ISO")
        for speed in ("0.099", "1.001", "nan", "inf", "0.2x", "0.2junk"):
            verify(own + ["--hidden", "--replay-speed", speed], 2, stderr="expected a number from 0.1 to 1")
        replay = own + ["--hidden", "--volume", "0", "--no-music", "--replay", missing + ".slp"]
        verify(replay + ["--replay-start", "6", "--replay-end", "5"], 2, stderr="at or after")
        verify(replay + ["--replay-start", "-124"], 2, stderr="integer Slippi frame")
        verify(replay + ["--replay-end", "2147483648"], 2, stderr="integer Slippi frame")
        verify(replay + ["--replay-start", "-123", "--replay-end", "-123", "--iso", missing], 1,
               stderr="cannot open ISO")
        verify(own + ["--hidden", "--replay-start", "0"], 2, stderr="require a rendered replay")
        verify(replay + ["--record-fps", "60"], 2, stderr="required together")
        verify(replay + ["--record-video", ""], 2, stderr="required together")
        schedule = scratch / "schedule.txt"
        output = scratch / "recording"
        record = replay + ["--record-video", str(output), "--record-schedule", str(schedule)]
        verify(record + ["--record-fps", "60", "--backend", "d3d11"], 2, stderr="requires the Windows Vulkan or D3D12")
        if os.name == "nt":
            d3d12 = record + ["--backend", "d3d12"]
            verify(d3d12 + ["--record-fps", "0"], 2, stderr="positive integer")
            verify(d3d12 + ["--record-fps", "60", "--record-size", "960x0"], 2, stderr="each dimension")
            verify(d3d12 + ["--record-fps", "60"], 2, stderr="cannot open --record-schedule")
            for invalid in ("", "nan", "inf", "67.2junk", "-123.1", "67,68", "67 68"):
                schedule.write_text(invalid + "\n", encoding="ascii")
                verify(d3d12 + ["--record-fps", "60"], 2, stderr="--record-schedule")
            schedule.write_text("-123\n67.2\n\n67.2\n0\n", encoding="utf-8-sig")
            verify(d3d12 + ["--record-fps", "60", "--record-size", "960x720", "--iso", missing], 1,
                   stderr="cannot open ISO")
        assert not output.exists()
        for args in (["--frames"], ["--frames=3"], ["--aspect=21:9"], ["--hidden", "--help"]):
            verify(own + ["--hidden"] + args, 2, stdout="Usage: melee_source")
        verify(own + ["--hidden", "--p2p-unknown", "1"], 2, stderr="unknown option --p2p-unknown")
        verify(own + ["--hidden", "--vanilla-only", "--gecko-codes", missing], 2,
               stderr="--vanilla-only cannot be combined with --gecko-codes")
        # The effect checker dispatches before the game: 2 (not checked) without a disc it can open, and
        # its stdout carries only its JSON lines (none here), never the log.
        assert verify(own + ["--hidden", "--iso", missing, "--check-effect", missing], 2, stderr="cannot open ISO").strip() == ""
        assert verify(own + ["--hidden", "--check-effects", missing, "--csv", missing + ".csv"], 2, stderr="need --iso").strip() == ""
        if not texture_packs:
            for flag in ("--custom-textures",):
                assert flag not in published
                verify(own + ["--no-dialogs", "--hidden", flag, "--list-audio-devices"], 2,
                       stdout="Usage: melee_source")
        assert "--dump-options" not in help_text
        verify(own + ["--hidden", "--no-dialogs", "--dump-options"], 2, stdout="Usage: melee_source")
        print(f"{len(published)} command-line options parsed without a disc or window")


if __name__ == "__main__":
    if len(sys.argv) in (4, 5) and sys.argv[2] == "--cli":
        check_cli(sys.argv[1], squad=sys.argv[3] == "1", texture_packs=len(sys.argv) == 4 or sys.argv[4] == "1")
    elif len(sys.argv) == 2:
        check(sys.argv[1])
    else:
        sys.exit(__doc__)
