"""Exercise agent launch paths using fake player data and a private temp folder."""
import _winapi
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def check(exe, case):
    with tempfile.TemporaryDirectory(prefix="mu_agent_guard_") as scratch:
        work = Path(scratch)
        local, roaming, temp = (work / name for name in ("local", "roaming", "temp"))
        profile = local / "Nucleus Client"
        profile.mkdir(parents=True)
        roaming.mkdir()
        temp.mkdir()
        env = {k: v for k, v in os.environ.items() if not k.startswith(("MELEE_", "YOUGAME_"))}
        env.update(LOCALAPPDATA=str(local), APPDATA=str(roaming), USERPROFILE=scratch, HOME=scratch,
                   TEMP=str(temp), TMP=str(temp), MELEE_AGENT_COPY="1", MELEE_NO_GC_ADAPTER="1")

        def launch(*args, cwd=work, **overrides):
            user_args = [] if "--settings-interface" in args else ["--user-dir", str(work / "user")]
            return subprocess.run(
                [str(exe), "--no-dialogs", *user_args, *args],
                cwd=cwd, env=dict(env, **overrides), stdin=subprocess.DEVNULL, capture_output=True,
                text=True, errors="replace", timeout=15,
                creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NO_WINDOW,
            )

        def refused(result, source):
            assert result.returncode == 2 and f"agent: {source} points into the player data folder" in result.stderr, result

        if case == "junction":
            settings = profile / "settings.ini"
            settings.write_text("volume=37\n", encoding="utf-8")
            alias = work / "junction"
            _winapi.CreateJunction(str(profile), str(alias))
            try:
                for path in (alias / "SETTINGS.ini", alias / "new" / "settings.ini"):
                    refused(launch("--settings-interface", "describe", "--settings-path", str(path)), "--settings-path")
                refused(launch("--version", cwd=alias), "the launch directory")
                refused(launch("--version", TEMP=str(alias), TMP=str(alias)), "the system temp folder")
            finally:
                alias.rmdir()
        elif case == "gecko":
            settings = work / "settings.ini"
            settings.write_text("volume 37\n", encoding="utf-8")
            target = profile / "GeckoCodes.ini"
            target.write_text("[Gecko]\n$Fake player code\n04000000 00000000\n", encoding="utf-8")
            try:
                (settings.parent / target.name).symlink_to(target)
            except OSError as error:
                if error.winerror != 1314:
                    raise
                print("skipped: creating a file symlink requires Windows Developer Mode or symlink privilege")
                sys.exit(77)
            result = launch("--settings-interface", "describe", "--settings-path", str(settings))
            assert not result.stdout, result.stdout[:200]
            refused(result, "the Gecko codes file")
        elif case == "replay":
            replay = profile / "match.slpz"
            replay.write_bytes(struct.pack(">6I", 0, 24, 25, 25, 25, 0))  # valid header with no payload
            comm = work / "comm.json"
            for contents in ({"replay": str(replay)}, {"queue": [{"path": str(replay)}]}):
                comm.write_text(json.dumps(contents), encoding="utf-8")
                refused(launch("--headless", "--settings-path", str(work / "settings.ini"), "-i", str(comm)),
                        "the replay path")
        elif case == "plugins":
            for flag in ("--list-plugins", "--print-info"):
                refused(launch(flag, "--settings-path", str(work / "settings.ini"), MELEE_FIGHTER_PLUGINS=str(profile)),
                        "MELEE_FIGHTER_PLUGINS")
            refused(launch("--print-info", "--fighters-dir", str(profile)), "--fighters-dir")
            refused(launch("--print-info", "--settings-path", str(profile / "settings.ini")), "--settings-path")
            refused(launch("--version", MELEE_GAME_DLL=str(profile / "melee_game.dll")), "MELEE_GAME_DLL")
        elif case == "cleanup":
            parent = temp / "nucleus-agent"
            parent.mkdir()
            with subprocess.Popen([sys.executable, "-c", "pass"], creationflags=subprocess.CREATE_NO_WINDOW) as child:
                assert child.wait(timeout=10) == 0
                dead_pid = child.pid

            def folder(pid, token, marker=None, *, root=parent):
                owner = f"{pid}-{token * 32}"
                path = root / f"nucleus-agent-{owner}"
                path.mkdir()
                (path / "sentinel").write_text("keep", encoding="utf-8")
                if marker is not None:
                    (path / ".nucleus-agent-owner").write_bytes((marker or owner).encode("ascii") + b"\n")
                return path

            stale = folder(dead_pid, "a", "")
            unmarked = folder(dead_pid, "b")
            mismatched = folder(dead_pid, "c", f"{dead_pid}-{'d' * 32}")
            live = folder(os.getpid(), "e", "")
            outside = folder(dead_pid, "f", "", root=temp)
            malformed = folder(dead_pid, "x", "")
            settings = launch("--settings-interface", "describe", "--settings-path", str(work / "settings.ini"))
            assert settings.returncode == 0 and not settings.stderr and stale.is_dir(), settings
            info = launch("--print-info", "--settings-path", str(work / "settings.ini"))
            assert info.returncode == 0 and stale.is_dir() and isinstance(json.loads(info.stdout)["cpu_supported"], bool), info
            result = launch("--version")
            assert result.returncode == 0, result
            assert not stale.exists() and f"removed stale temporary user folder {stale}" in result.stderr, result
            for kept in (unmarked, mismatched, live, outside, malformed):
                assert (kept / "sentinel").read_text(encoding="utf-8") == "keep", kept
        print(f"agent path guard: {case} passed")


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), sys.argv[2])
