"""Compare real HUD pixels and match digests for three shield preferences, then play a Direct pair."""

from contextlib import redirect_stdout
import os
from pathlib import Path
import re
import sys
import tempfile

from game_launch import OFFLINE_STUBS, SKIP, fresh_env, port_base, require_disc
from css_shield_picker_test import png
from match_digest_test import BOOT_FRAMES, HERE, RECORDED, read_digest_csv, rows_digest, run_game
import online_quad


FIXED = "4DE6E6"  # Cyan from the picker
CUSTOM = "E42F9F"
RETAIL_P1 = "991A1A"


def play_offline(exe, iso, dll, root, name, color, artifacts):
    run = root / name
    ppm = run / "hud.ppm"
    env = fresh_env(**OFFLINE_STUBS, MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1",
                    MELEE_TEST_CAPTURE_MATCH_FRAME="195")
    extra = ["--rng-seed", "0x12345678", "--frames", str(BOOT_FRAMES), "--load-settings", "--backend", "d3d12",
             "--window", "960x720", "--capture", str(ppm), "--script", str(HERE / "fixtures" / "digest_vs.txt"),
             "--match", "31:11:13"]
    preference = f"shield_colorp1 {color}\n" if color else ""
    status = run_game(exe, iso, run, env, extra, settings=f"discordon 0\naspect_ratio 1\n{preference}")
    log = (run / "port.log").read_text(errors="replace")
    (artifacts / f"{name}.log").write_text(log, encoding="utf-8")
    assert status == 0 and ppm.is_file(), f"{name}: client exited {status}; HUD capture exists: {ppm.is_file()}"
    assert "capture: match frame 195 " in log, f"{name}: capture was taken on a different match frame"
    digest_path = run / "digest.csv"
    digest = rows_digest(read_digest_csv(digest_path, digest_path.read_text(encoding="utf-8-sig")))
    assert digest == RECORDED, f"{name}: match digest {digest} differs from {RECORDED}"
    print(f"{name}: 900 match frames match the recorded digest {digest}", flush=True)
    return ppm


def verify_hud(default, fixed, custom):
    captures = [p.read_bytes().split(b"\n", 3) for p in (default, fixed, custom)]
    assert all(header[:3] == captures[0][:3] for header in captures)
    width, height = map(int, captures[0][1].split())
    default, fixed, custom = (data[3] for data in captures)
    retail_rgb = bytes.fromhex(RETAIL_P1)
    # The neutral emblem texture and its opacity scale the RGB change equally in all channels.
    # Measure visible pixels in P1's HUD and require the same scale for both independent colors.
    expected = tuple(v - r for color in (FIXED, CUSTOM) for v, r in zip(bytes.fromhex(color), retail_rgb))
    length_squared = sum(v * v for v in expected)
    matching = 0
    for y in range(height * 83 // 100, height * 97 // 100):
        for x in range(width * 13 // 100, width * 33 // 100):
            i = 3 * (y * width + x)
            observed = tuple(frame[i + c] - default[i + c] for frame in (fixed, custom) for c in range(3))
            scale = sum(a * b for a, b in zip(expected, observed)) / length_squared
            if scale > 0.20 and all(abs(got - scale * want) <= 5 for got, want in zip(observed, expected)):
                matching += 1
    assert matching >= 100, f"only {matching} P1 emblem pixels follow all three RGB values"
    print(f"{matching} P1 emblem pixels match Default #{RETAIL_P1}, Cyan #{FIXED}, and Custom #{CUSTOM}")


def verify_pair(exe, iso, dll, root, artifacts):
    out = root / "direct"
    for slot, color in enumerate((FIXED, CUSTOM), 1):
        player = out / f"p{slot}"
        player.mkdir(parents=True)
        (player / "settings.ini").write_text(f"discordon 0\nshield_color_online {color}\n", encoding="ascii")
    env = fresh_env("MELEE_TEST_", "QUAD_SLOT", MELEE_GAME_DLL=str(dll), MELEE_ONLINE_TEST_TIMER="10")
    with (artifacts / "direct-pair.log").open("w", encoding="utf-8") as report, redirect_stdout(report):
        result = online_quad.main(["--slippi-direct", "--engines", str(exe), "--iso", iso, "--out", str(out),
                                   "--base-port", str(port_base(80)), "--frames", "2600", "--extra",
                                   "--backend", "d3d12", "--load-settings", "--fighters-dir", "none"], environ=env)
    report = (artifacts / "direct-pair.log").read_text(encoding="utf-8")
    print(report)
    assert result == 0, "the Direct pair did not agree on all checksums"
    for slot, remote in enumerate((CUSTOM, FIXED), 1):
        log = (out / f"p{slot}" / "port.log").read_text(errors="replace")
        received = re.findall(r"^.*opponent .* shield colour .*$", log, re.MULTILINE)
        print(f"P{slot}: {received}")
        assert any(line.endswith(remote) for line in received), f"P{slot} never received peer color #{remote}"


def main(exe):
    found = require_disc(exe)
    if not found:
        return SKIP
    exe, iso, dll = found
    with tempfile.TemporaryDirectory(prefix="mu-shield-hud-") as temp:
        root = Path(temp)
        artifacts = Path(os.environ.get("MU_GAME_ARTIFACTS", root / "artifacts"))
        artifacts.mkdir(exist_ok=True)
        default, fixed, custom = [play_offline(exe, iso, dll, root, name, color, artifacts)
                                  for name, color in (("default", None), ("fixed", FIXED), ("custom", CUSTOM))]
        png(artifacts / "01-custom-hud.png", custom)
        verify_hud(default, fixed, custom)
        verify_pair(exe, iso, dll, root, artifacts)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
