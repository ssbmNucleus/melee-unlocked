"""Check real startup exits, including refusals before and after renderer creation."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
FILES = ["main.cpp", "startup_early.cpp", "startup_parse.cpp", "startup_launch.cpp"]


def launch(exe, args, cwd, **env_diff):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("MELEE_TEST_", "MU_STARTUP_"))
           and k not in {"MELEE_NO_GC_ADAPTER", "MELEE_LAG_TEST"}}
    env.update(MELEE_AGENT_COPY="1", **env_diff)
    return subprocess.run([str(exe), *args], cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                          capture_output=True, encoding="utf-8", errors="replace", timeout=30,
                          creationflags=(subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NO_WINDOW)
                          if os.name == "nt" else 0)


def check(exe, trace):
    for file in FILES:
        text = re.sub(r"//[^\n]*|/\*.*?\*/", "", (ROOT / "port/app" / file).read_text(), flags=re.S)
        assert not re.search(r"\b(?:ExitProcess|TerminateProcess|_Exit|exit|quick_exit)\s*\(", text), file

    with tempfile.TemporaryDirectory(prefix="startup_exit_") as tmp:
        root = Path(tmp)
        dummy = root / "dummy.iso"
        dummy.write_bytes(b"GALE01" + bytes(65536 - 6))
        missing_sys = ["--sys-dir", str(root / "missing" / "Sys")]
        # The vanilla check runs after Sys preparation. Empty stand-ins let it reach the disc check.
        fixture_sys = root / "fixture" / "Sys"
        fixture_sys.mkdir(parents=True)
        for menu in ("GameSetup_gui.dat", "slpCSS.dat", "SlippiCSS_gui.dat"):
            (fixture_sys / menu).touch()
        unattended = ["--hidden", "--no-dialogs", "--volume", "0", "--no-music"]
        cases = [
            ("help", ["--help"], 0, "Usage:", None),
            ("version", ["--version"], 0, "", None),
            ("metadata", ["--print-info"], 0, '"public_build"', None),
            ("prewarm", ["--prewarm-only", "--invalid"], 64, "unsupported prewarm-only option", None),
            ("missing-value", ["--frames"], 2, "Usage:", 0),
            ("unknown", ["--not-a-real-flag"], 2, "Usage:", 0),
            ("conflict", ["--vanilla-only", "--lag-test"], 2, "cannot be combined", 0),
            ("list-devices", ["--list-audio-devices"], 0, "", 0),
            ("cosmetics", ["--cosmetic-status"], 0, "", 0),
            ("missing-disc", [], 2, "Usage:", 0),
            ("no-file", ["--iso", str(root / "missing.iso")], 1, "cannot open ISO", 0),
            ("sys-refusal", ["--headless", *missing_sys, "--iso", str(dummy)], 2, "files are missing", 0),
            ("vanilla-refusal", ["--headless", "--vanilla-only", "--sys-dir", str(fixture_sys), "--iso", str(dummy)],
             2, "--vanilla-only requires an unmodified Melee NTSC 1.02 ISO", 0),
        ]
        if os.name == "nt":
            cases += [
                ("panel", ["--settings-window", "--settings-standby", "4294967295"], 0, "", 1),
                ("threaded-refusal", ["--threaded-renderer", *missing_sys, "--iso", str(dummy)], 2,
                 "startup: window and renderer ready", 0),
            ]
        for name, args, code, message, stage in cases:
            cwd = root / name
            cwd.mkdir()
            own = ["--user-dir", str(cwd / "user"), "--settings-path", str(cwd / "settings.ini"),
                   "--log-file", str(cwd / "port.log")]
            prefix = unattended + own if stage is not None else []
            result = launch(exe, [*prefix, *args], cwd, MELEE_NO_GC_ADAPTER="1")
            output = result.stdout + result.stderr
            assert result.returncode == code and message in output, (name, result.returncode, output)
            assert not list(cwd.rglob("melee_port_crash*")) and not list(cwd.rglob("*.dmp")), name
            if trace and stage is not None:
                assert f"startup cleanup complete ({code}, stage {stage})" in result.stderr, (name, output)
        print(f"{len(cases)} startup exits matched code, diagnostics and crash-file expectations")


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), trace=len(sys.argv) > 2)
