"""Open a multi-DAT Particles post, install Shine, and restore Standard for P1."""
# SPDX-License-Identifier: GPL-3.0-or-later
import io
import json
import os
from pathlib import Path
import sys
import tempfile
from zipfile import ZipFile

from game_launch import OFFLINE_STUBS, ROOT, fresh_env, require_disc
from menu_archive_behavior_test import MODS, pads
from menu_archive_site import site
from agent_launch import launch_agent
from companion_texture_diagnostic import read_disc_file
import game_pace


def main():
    disc = require_disc(sys.argv[1])
    fixtures = os.environ.get("MU_FX_SLOTS_DIR")
    if disc is None or not fixtures:
        print("skipped: requires the NTSC 1.02 disc and MU_FX_SLOTS_DIR")
        return 77
    exe, iso, dll = disc
    folder = Path(tempfile.mkdtemp(prefix="effect-parts-gallery-"))
    print(f"Particles test artifacts in {folder}", flush=True)
    blue = (Path(fixtures) / "real-files" / "17101.dat").read_bytes()
    gun = bytearray(read_disc_file(Path(iso), "PlFx.dat"))
    gun[0x20 + 82144 + 1] ^= 8
    post = io.BytesIO()
    with ZipFile(post, "w") as archive:
        archive.writestr("EfFxData.dat", blue)
        archive.writestr("PlFx.dat", gun)

    script = folder / "pad.txt"
    browse = [(680, "A"), (760, "DD"), (820, "DD"), (1000, "A"), (1200, "A"), (1600, "DD"), (1660, "A"),
              (1770, "A")]
    install = [(1960, "A"), (2050, "DD"), (2100, "DD"), (2150, "DD"), (2240, "A")]
    manage = [(2500, "B"), (2600, "B"), (2700, "B"), (2800, "B"), (2920, "DD"), (3020, "A"),
              (3110, "DD"), (3150, "DD"), (3230, "A"), (3380, "A"), (3500, "DL"), (3620, "A")]
    script.write_text(pads(MODS + browse + install + manage), encoding="ascii")
    (folder / "settings.ini").write_text("modsparticles 1\nstartup 0\ndiscordon 0\nvolume 0\n", encoding="ascii")
    scale = game_pace.time_scale()
    with site(post.getvalue(), b"", b"", gallery=True, effects=True, first_name="Effects.zip") as (url, _, _):
        env = game_pace.scaled_env(fresh_env("MELEE_TEST_", "SLIPPI_", MELEE_GAME_DLL=str(dll), **OFFLINE_STUBS), scale)
        env["MELEE_TEST_MOD_BROWSER_API"] = url
        with launch_agent(exe, iso, folder, timeout=100, env=env, cwd=folder,
                          sys_dir=ROOT / "port/slippi_sys",
                          extra=["--load-settings", "--script", str(script), "--frames", "3900",
                                 "--window", "1280x960", "--capture", str(folder / "parts.ppm"),
                                 "--capture-sim-frame", "2010"]) as game:
            assert game.wait() == 0 and not game.timed_out
    log = (folder / "port.log").read_text(errors="replace")
    game_pace.check_pace(log, scale, 3900, "Particles gallery")
    assert log.index("Blue Laser Ring Pack\" opened") < log.index("post 201 offers 3 effect parts")
    assert "effect file EfFxData.dat published again" in log
    state = json.loads((folder / "CosmeticMods/state.json").read_text(encoding="utf-8"))
    asset, = state["catalog"]["assets"]
    assert (asset["target_path"], asset["costume"]) == ("EfFxData.dat", "Shine")
    picks = state["profile"]["effect_picks"]["EfFxData.dat"]["Shine"]
    assert picks == [{"color": asset["id"], "online": True}, {}, *[{"color": asset["id"]}] * 3]
    assert list(folder.glob("parts*.ppm")), "missing capture of the checked part"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
