"""Map tracked Sys assets from the checkout to installs and release stages."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import NamedTemporaryFile


SYS_DIRS = {"port/slippi_sys": "Sys", "port/slippi_sys_playback": "SysPlayback",
            "port/slippi_sys_general": "slippi_sys_general"}
DELTAS = Path("port/sys_deltas")
DSP = Path("GC/dsp_coef.bin")
DSP_SHA256 = "c41e7d9f763da40983e83a5291cbecec1f536fd8b08ac6dda05eab33f57501ea"


def disc_deltas(root):
    return json.loads((root / DELTAS / "manifest.json").read_text(encoding="utf-8"))["files"]


def tracked_sys(root, *, install=False, revision=None):
    """Return source and destination pairs, excluding docs and generated disc data."""
    git = shutil.which("git")
    listing = ["ls-tree", "-rz", "--name-only", revision] if revision else ["ls-files", "-z"]
    paths = subprocess.check_output([git, *listing, "--", *SYS_DIRS], cwd=root).decode("utf-8")
    generated = {"gamefiles/gale01/" + f["target"].casefold() for f in disc_deltas(root)}
    for source in dict.fromkeys(filter(None, paths.split("\0"))):
        prefix, relative = source.split("/", 2)[1:]
        top = relative.split("/", 1)[0].casefold()
        if relative.casefold() in generated or top in {"readme.md", "user"} or top.startswith(".git"):
            continue
        if install and top == "gamesettings":
            continue
        yield Path(source), Path(SYS_DIRS["port/" + prefix]) / relative


def sync_install_sys(root, install):
    install = install.resolve()
    copied = 0
    for source, relative in tracked_sys(root, install=True):
        src, dst = root / source, install / relative
        if dst.resolve() != dst:
            raise ValueError(f"Sys data path is redirected: {dst}")
        if not dst.is_file() or src.stat().st_mtime_ns > dst.stat().st_mtime_ns:
            dst.parent.mkdir(parents=True, exist_ok=True)
            with NamedTemporaryFile(dir=dst.parent, delete=False) as pending:
                temporary = Path(pending.name)
            try:
                shutil.copy2(src, temporary)
                temporary.replace(dst)
            finally:
                temporary.unlink(missing_ok=True)
            copied += 1
    return copied


def copy_file(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def stage_release_sys(root, stage):
    coefficient = root / "port/slippi_sys" / DSP
    if hashlib.sha256(coefficient.read_bytes()).hexdigest() != DSP_SHA256:
        raise ValueError(f"unrecognized free DSP coefficient table: {coefficient}")
    for source, relative in tracked_sys(root):
        copy_file(root / source, stage / relative)
    playback_dsp = stage / "SysPlayback" / DSP
    if not playback_dsp.is_file():
        copy_file(coefficient, playback_dsp)
    copy_file(root / DELTAS / "manifest.json", stage / "deltas/manifest.json")
    deltas = disc_deltas(root)
    for entry in deltas:
        delta = entry["delta"]
        copy_file(root / DELTAS / delta, stage / "deltas" / delta)
    return {entry["target"] for entry in deltas}
