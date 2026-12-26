"""The optional installed Wolf and Shulk fixtures used by game-tier tests."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import launch_agent

SKIP = 77
FIGHTERS = ("shulk", "wolf")


def stage_fixtures(dll, destination):
    configured = os.environ.get("MU_TEST_FIGHTERS_DIR")
    source = Path(configured) if configured else Path(dll).parent / "fighters"
    missing = [path for name in FIGHTERS for path in
               (source / name / "fighter.json", source / f"{name}.mufighter") if not path.is_file()]
    # A set variable, or a fighters folder that exists but is incomplete, was asked for.
    if missing and (configured or (os.name == "nt" and source.exists())):
        listed = ", ".join(str(path) for path in missing)
        where = (f"MU_TEST_FIGHTERS_DIR is {source}" if configured
                 else f"the fighters folder beside the game library ({source}) is incomplete")
        raise SystemExit(
            f"{where}, which is not the Wolf and Shulk fixture (missing {listed}). "
            "Point MU_TEST_FIGHTERS_DIR at the fixture folder, or unset it and remove an "
            "incomplete fighters folder to skip these tests. A wrong path is not a skip.")
    if os.name != "nt":
        print("skipped: native Wolf and Shulk fighter plugins need Windows")
        return False
    if missing:
        print("skipped: install the Wolf and Shulk fixture data and plugins or set MU_TEST_FIGHTERS_DIR "
              f"(missing {', '.join(str(path) for path in missing)})")
        return False
    for name in FIGHTERS:
        shutil.copytree(source / name, destination / name)
        # Exercise the exact-file approval path, including when the source fixture is signed.
        shutil.copyfile(source / f"{name}.mufighter", destination / f"{name}.mufighter")
    return True


def approve_plugins(exe, iso, folder, fighters, env, names=FIGHTERS):
    for name in names:
        file = fighters / f"{name}.mufighter"
        with launch_agent(exe, iso, folder, timeout=20, env=env, extra=["--approve-plugin", str(file)]) as run:
            status = run.wait()
            if status or run.timed_out:
                raise AssertionError(f"approval of {file.name} exited {status}: {read_log(folder, 'log.txt')}")


def read_log(folder, name="port.log"):
    return (folder / name).read_text(encoding="utf-8", errors="replace")


def verified_log(folder, dll, digest):
    log = read_log(folder)
    loaded = re.search(r"^source port: (.+\.dll) at ", log, re.M | re.I)
    assert loaded, f"{folder}: no loaded game DLL in the log"
    path = Path(loaded[1]).resolve()
    assert path == dll and hashlib.sha256(path.read_bytes()).hexdigest() == digest, (path, dll)
    print(f"{folder.name}: loaded game DLL SHA-256 {digest}")
    return log


def require_fighter(log, name):
    assert re.search(rf"\[plugin\] {name}\.mufighter: {name.title()} \(", log), f"{name} plugin did not load"
    assert re.search(rf"\[ak\] {name.title()} \(.+\): kind \d+, ready", log), f"{name} fighter was not ready"
