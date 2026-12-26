"""Verify rejected output paths and the shader-cache location with fake XDG folders."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(exe, xvfb=None):
    with tempfile.TemporaryDirectory(prefix="mu_linux_agent_") as scratch:
        work = Path(scratch)
        home, data, config, cache, temp = (work / name for name in ("home", "data", "config", "cache", "temp"))
        for path in (home, data, config, cache, temp):
            path.mkdir()
        profile = data / "MeleeUnlocked"
        profile.mkdir()
        alias = work / "alias"
        alias.symlink_to(profile, target_is_directory=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("MELEE_", "YOUGAME_"))}
        env.update(HOME=str(home), XDG_DATA_HOME=str(data), XDG_CONFIG_HOME=str(config), XDG_CACHE_HOME=str(cache),
                   TMPDIR=str(temp), MELEE_AGENT_COPY="1", LIBGL_ALWAYS_SOFTWARE="1")

        def launch(*args, prefix=()):
            return subprocess.run([*prefix, str(exe), *args], cwd=work, env=env, stdin=subprocess.DEVNULL,
                                  capture_output=True, text=True, errors="replace", timeout=45)

        for flag in ("--capture", "--state-digest", "--graphics-self-test"):
            result = launch("--headless", flag, str(alias / "new" / "output"))
            assert result.returncode == 2 and f"agent: {flag} points into the player data folder" in result.stderr, result
        assert not list(profile.iterdir()), profile

        if xvfb:
            capture = work / "smoke.ppm"
            result = launch("--graphics-self-test", str(capture), prefix=(xvfb, "-a"))
            assert result.returncode == 0 and capture.is_file(), result
            parent = temp / f"nucleus-agent-{os.getuid()}"
            assert f"agent: removed temporary user folder {parent}/nucleus-agent-" in result.stdout + result.stderr, result
            assert not (cache / "melee-unlocked").exists(), cache
            assert not (home / ".cache" / "melee-unlocked").exists(), home
            assert not list(parent.iterdir()), parent
        print("Linux agent output paths passed" + (" and used an isolated shader cache" if xvfb else ""))


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), sys.argv[2] if len(sys.argv) > 2 else None)
