"""Boot against a fake Windows player profile. An agent invocation only boots in agent mode."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, test_backend_args  # noqa: E402
from game_lock import game_lock  # noqa: E402
from game_launch import require_disc
from run_tests import shared_shader_dir  # noqa: E402
SKIP = 77


def directory_snapshot(root):
    entries = {Path("."): (0, root.stat().st_mtime_ns)}
    for path in root.rglob("*"):
        info = path.lstat()
        entries[path.relative_to(root)] = (info.st_size, info.st_mtime_ns)
    return entries


def check(exe, explicit_only=False, music_packs=True):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    with tempfile.TemporaryDirectory(prefix="mu_agent_user_dir_") as scratch:
        work = Path(scratch)
        local, roaming, temp = (work / name for name in ("local", "roaming", "temp"))
        profile = local / "Nucleus Client"
        profile.mkdir(parents=True)
        roaming.mkdir()
        temp.mkdir()
        marker = profile / "keep.txt"
        marker.write_text("fake player data\n", encoding="utf-8")
        before = marker.stat().st_mtime_ns
        # Launch a disposable copy so regressions cannot write into the build or install.
        program = work / "program"
        program.mkdir()
        isolated_exe = shutil.copy2(exe, program)
        program_before = directory_snapshot(program)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("MELEE_", "YOUGAME_"))}
        env.update(LOCALAPPDATA=str(local), APPDATA=str(roaming), USERPROFILE=scratch, HOME=scratch,
                   TEMP=str(temp), TMP=str(temp), MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1")
        args = [isolated_exe, "--iso", str(Path(iso).resolve()), "--hidden", "--no-dialogs", "--volume", "0", "--no-music",
                "--fast", "--frames", "120", "--sys-dir", str(ROOT / "port" / "slippi_sys"),
                "--settings-path", str(work / "settings.ini"), "--fighters-dir", "none"]
        user = work / "user"

        def boot(mode, run_env, use_explicit_dir=False):
            if use_explicit_dir:
                log = user / "melee_port.log"
                shaders = shared_shader_dir(work / "shaders")
                launch_args = ["--user-dir", str(user), "--shader-cache", str(shaders)]
            else:
                log = work / f"{mode}.log"
                launch_args = ["--headless", "--log-file", str(log)]
            with game_lock(f"agent_user_dir {mode}"):
                result = subprocess.run(args + test_backend_args(launch_args) + launch_args,
                                        cwd=program, env=run_env, timeout=60 * COVERAGE_TIMEOUT_FACTOR,
                                        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NO_WINDOW)
            output = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""
            assert result.returncode == 0, (mode, result.returncode, output, result.stdout)
            return output

        for use_explicit_dir in ((True,) if explicit_only else (False, True)):
            agent = boot("agent", dict(env, MELEE_AGENT_COPY="1"), use_explicit_dir)
            program_after = directory_snapshot(program)
            changed = sorted(str(path) for path in program_before.keys() | program_after.keys()
                             if program_before.get(path) != program_after.get(path))
            assert not changed, f"agent wrote beside the program: {', '.join(changed)}"

            qualifier = "" if use_explicit_dir else "temporary "
            folders = re.findall(rf"^agent: using {qualifier}user folder (.+)$", agent, re.MULTILINE)
            assert len(folders) == 1, agent
            used = Path(folders[0])
            if use_explicit_dir:
                assert used.samefile(user), used
                tracks = used / "MusicPacks" / "Tracks.txt"
                if music_packs:
                    assert "\n/audio/" in tracks.read_text(encoding="utf-8"), tracks
                else:
                    assert not tracks.parent.exists(), tracks.parent
                assert (used / "Borders").is_dir(), used
            else:
                assert used.parent.samefile(temp / "nucleus-agent") and not used.exists(), used
                assert list(local.iterdir()) == [profile]
            assert "sysgen: built " in agent and str(used / "Generated" / "SysGenerated") in agent, agent
            print(f"agent: generated Sys in {used} and left the program folder untouched")

        assert list(profile.iterdir()) == [marker] and marker.stat().st_mtime_ns == before
        assert marker.read_text(encoding="utf-8") == "fake player data\n"
        print("agent: left fake player data untouched")

        if explicit_only or os.environ.get("MELEE_AGENT_COPY") == "1":
            return 0
        player = boot("player", env)
        generated = profile / "User" / "SysGenerated"
        assert "sysgen: built " in player and str(generated) in player, player
        assert list(generated.rglob("*.dat")), generated
        print(f"player: generated Sys in {generated}")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--explicit-user-dir", action="store_true")
    parser.add_argument("--no-music-packs", action="store_true")
    args = parser.parse_args()
    sys.exit(check(args.exe.resolve(), explicit_only=args.explicit_user_dir, music_packs=not args.no_music_packs))
