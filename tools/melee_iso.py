"""Find the test disc from --iso, the environment, or a local test install."""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def find_iso(explicit=None, *, install=None):
    """Returns a Path, or None when nothing plausible is on this machine."""
    if explicit:
        path = Path(explicit)
        return path if path.is_file() else None
    for name in ("MELEE_ISO", "MELEE_TEST_ISO"):
        env = os.environ.get(name)
        if env and Path(env).is_file():
            return Path(env)
    for folder in (install, ROOT):
        if folder is not None:
            local = Path(folder) / "melee.iso"
            if local.is_file():
                return local
    return None


def require_iso(explicit=None, *, install=None):
    path = find_iso(explicit, install=install)
    if not path:
        raise SystemExit(
            "cannot find the Melee NTSC 1.02 ISO. Pass --iso, set MELEE_ISO or MELEE_TEST_ISO, "
            "or put melee.iso beside the test executable or at the root of the checkout."
        )
    return path
