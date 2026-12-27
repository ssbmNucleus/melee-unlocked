"""Manual Particles audit. Build effect_catalog_probe and melee_source. See docs/guide/areas/effects.md."""
import argparse
import io
import json
import os
from pathlib import Path
import re
import sys
from zipfile import ZipFile

from PIL import Image, ImageChops

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "port/tests"))
from game_launch import OFFLINE_STUBS, fresh_env
from menu_archive_site import site
from agent_launch import launch_agent
from game_lock import game_lock


def run(folder, api, task=None, extra=(), trace=None):
    folder.mkdir(parents=True, exist_ok=True)
    env = fresh_env("MELEE_TEST_", "SLIPPI_", **OFFLINE_STUBS, MELEE_NO_GC_ADAPTER="1",
                    TMP=str(folder), TEMP=str(folder), TMPDIR=str(folder))
    if api:
        env["MELEE_TEST_MOD_BROWSER_API"] = api
    else:
        del env["MELEE_TEST_MOD_BROWSER_API"]
    if task:
        env["MU_STARTUP_INSPECT"] = "1"
        (folder / "task.json").write_text(json.dumps(task), encoding="utf-8")
    if trace:
        env.update(MELEE_TEST_TRACE_EFFECT_PICKS="1", MELEE_TEST_CAPTURE_MATCH_FRAME=str(trace))
    exe = args.bin / ("effect_catalog_probe.exe" if task else "melee_source.exe")
    env["MELEE_GAME_DLL"] = str((args.bin / "melee_game.dll").resolve())
    (folder / "settings.ini").write_text("modsparticles 1\nstartup 0\ndiscordon 0\nvolume 0\n")
    with launch_agent(exe, args.iso, folder, timeout=1800 if task and task.get('live') else 120, env=env,
                      extra=["--load-settings", "--frames", "1", *extra] if task else ["--load-settings", *extra]) as game:
        failed = game.wait() or game.timed_out
    label = "draw" if not task else "remove" if "remove" in task else "menu"
    (folder / "port.log").replace(folder / f"{label}.log")
    (folder / "log.txt").replace(folder / f"{label}.txt")
    if failed:
        raise RuntimeError(f"Client failed, see {folder}")
    if task:
        result = json.loads((folder / "result.json").read_text(encoding="utf-8"))
        if "error" in result:
            raise RuntimeError(f"{folder}: {result['error']}")
        return result
    return (folder / "draw.log").read_text(errors="replace")


def capture(folder, fighter, pad, frame, count):
    folder.mkdir(exist_ok=True, parents=True)
    script = folder / "move.txt"
    # Counter needs an incoming hit. Have P2 fire a Falco laser into it.
    counter = fighter == 9 and pad == "sy=-127 B"
    opponent = 20 if counter else fighter
    inputs = f"176 p=2 B\n179 p=2\n200 p=1 {pad}\n203 p=1" if counter else f"176 {pad}\n179"
    script.write_text(f"@match\n{inputs}\n")
    log = run(folder, OFFLINE_STUBS["MELEE_TEST_MOD_BROWSER_API"], extra=[
        "--boot-match", "--match", f"32:{fighter}:{opponent}/x1", "--script", str(script),
        "--frames", str(180 + frame + count), "--fast", "--time-base", "0", "--input-delay", "0", "--rng-seed", "0x12345678",
        "--backend", "d3d12", "--window", "960x720", "--capture", str(folder / "match.ppm"),
        "--capture-burst", str(count)], trace=frame)
    images = sorted(folder.glob("match*.ppm"))
    frames = re.findall(r"capture: .*?\.ppm match frame (\d+)", log)
    if len(images) != count or list(map(int, frames)) != list(range(frame, frame + count)):
        raise RuntimeError(f"Capture missed frames at {folder}")
    return log, images


def play(folder, result, move=None):
    part, target = move or result["part"], result["target"]
    fighter = {"Fox": 2, "Falco": 20, "Captain Falcon": 0, "Marth": 9}[args.fighter]
    if target in ("PlFx.dat", "PlFc.dat"):
        fighter = 2 if target == "PlFx.dat" else 20
    # Offline boot-match input starts during the countdown. Use the renderer's match clock for captures.
    moves = {"Shine": ("sy=-127 B", 55), "Laser": ("B", 66), "Laser ring": ("B", 62),
             "Blaster model": ("B", 62), "Fox Illusion": ("sx=127 B", 64), "Falco Phantasm": ("sx=127 B", 64),
             "Fire Fox": ("sy=127 B", 85), "Falcon Punch": ("B", 111), "Falcon Kick": ("sy=-127 B", 68),
             "Raptor Boost": ("sx=127 B", 60), "Sword trail": ("A", 55), "Shield Breaker": ("B", 81), "Counter": ("sy=-127 B", 94)}
    if part == "All effects" and fighter == 9:
        part = "Sword trail"
    if part == "Shared effects":
        alternatives = ["Falcon Kick", "Falcon Punch", "Raptor Boost"] if fighter == 0 else ["Shine", "Fire Fox", "Laser ring", "Fox Illusion"]
        for name in alternatives:
            sample = play(folder, result, name)
            if sample["drawn"] and sample["delta"]:
                break
        return sample
    pad, start = moves[part]
    if fighter == 20 and pad == "B":
        start += 12
    afterimage = target in ("PlFx.dat", "PlFc.dat") and pad == "sx=127 B"
    if afterimage:
        start = 72
    count = 24 if part in ("Counter", "Raptor Boost") or afterimage else 14
    stock = args.out / "standard" / f"{fighter}-{start}-{pad.split()[0]}"
    if len(list(stock.glob("match*.ppm"))) != count:
        capture(stock, fighter, pad, start, count)
    log, shots = capture(folder, fighter, pad, start, count)
    picked = re.search(rf"\[effect draw\] {re.escape(target)} kind=\d+ port=1 pick offset=\w+|\[particle color draw\] port=1 .*", log)
    # Save a real game frame at the largest difference, never a composite.
    scores = []
    for normal, shot in zip(sorted(stock.glob("match*.ppm")), shots, strict=True):
        with Image.open(normal) as a, Image.open(shot) as b:
            diff = ImageChops.difference(a, b)
            scores.append(sum(i % 256 * n for i, n in enumerate(diff.histogram())))
    best = scores.index(max(scores))
    with Image.open(shots[best]) as shot:
        shot.save(folder / "match.png")
    for shot in shots:
        shot.unlink()
    print("draw", picked[0] if picked else "missing", "frame", start + best, "delta", scores[best], flush=True)
    return {"move": part, "drawn": bool(picked), "frame": start + best, "delta": scores[best]}


def package(folder, post):
    body = io.BytesIO()
    with ZipFile(body, "w") as archive:
        for i, file in enumerate(post["files"]):
            if "error" in file:
                raise RuntimeError(file["error"])
            name = Path(file["name"]).name
            archive.writestr(f"{i}/{name}", (folder / file["path"]).read_bytes())
    return body.getvalue()


def refusal(folder, url):
    from menu_archive_behavior_test import MODS, pads
    path = folder / "refusal.txt"
    path.write_text(pads(MODS + [(680, "A"), (760, "DD"), (820, "DD"), (1000, "A"),
                                 (1200, "A"), (1600, "DD"), (1660, "A"), (1810, "A")]))
    run(folder, url, extra=["--fast", "--script", str(path), "--frames", "2320", "--window", "1280x960",
                            "--capture", str(folder / "refusal.ppm"), "--capture-sim-frame", "2230"])
    with Image.open(next(folder.glob("refusal*.ppm"))) as shot:
        shot.save(folder / "refusal.png")


def check_post(folder, post):
    with site(package(args.replay, post), b"", b"", gallery=True, effects=True,
              first_name="parts.zip", effect_title=post["title"], effect_fighter=args.fighter) as (url, _, _):
        checklist = run(folder / "list", url, {"index": -1})
        rows = checklist["rows"]
        if args.walk and rows[0]["mark"] in ("Refused", "Broken"):
            if not rows[0]["reason"] or checklist["message"] != rows[0]["reason"] or len(checklist["message"]) > 36:
                raise RuntimeError(f"Missing initial refusal: {checklist}")
        print(post["id"], post["title"], rows, flush=True)
        if args.refusal and rows[0]["mark"] == "Refused":
            refusal(folder, url)
        for i, row in enumerate(rows):
            if row["mark"] != "-" or args.list or args.index is not None and args.index != i:
                continue
            path = folder / str(i)
            try:
                if args.walk:
                    run(path / "early", url, {"index": i, "early": True})
                result = run(path, url, {"index": i, "browse": args.fighter if args.walk else ""})
                try:
                    print(result["target"], result["part"], flush=True)
                    (path / "installed.json").write_bytes((path / "CosmeticMods/state.json").read_bytes())
                    row.update(play(path, result))
                    if not row["drawn"] or not row["delta"]:
                        row["error"] = "No selected draw" if not row["drawn"] else "No visible change"
                finally:
                    row.update(run(path, url, {"remove": True}))
            except Exception as error:
                print("ERROR", error, flush=True)
                row["error"] = str(error)
        return rows


def replay():
    catalog = json.loads((args.replay / "result.json").read_bytes())
    checked = failures = 0
    for post in catalog["posts"]:
        if args.post and post["id"] not in args.post:
            continue
        folder = args.out / str(int(post["id"]))
        folder.mkdir()
        try:
            with game_lock(f"Effect gallery post {post['id']}"):
                rows = check_post(folder, post)
        except Exception as error:
            print("ERROR", error, flush=True)
            rows = [{"name": "Post", "error": str(error)}]
        (folder / "rows.json").write_text(json.dumps(rows, indent=2))
        failures += sum("error" in row for row in rows)
        checked += sum(bool(row.get("removed")) for row in rows)
    print(checked, "parts removed,", failures, "errors")
    if failures or not args.list and not checked:
        sys.exit(1)



def main():
    global args
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "build-host/port/Release")
    parser.add_argument("--iso", type=Path, default=os.environ.get("MELEE_TEST_ISO"), required="MELEE_TEST_ISO" not in os.environ)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--fighter", choices=["Fox", "Falco", "Captain Falcon", "Marth"])
    parser.add_argument("--index", type=int)
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--refusal", action="store_true")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--walk", action="store_true", help="also check refusal text, early Manage and Browse picks")
    parser.add_argument("--post", type=int, nargs="+")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--live", action="store_true")
    mode.add_argument("--local", type=int)
    mode.add_argument("--replay", type=Path)
    args = parser.parse_args()
    if args.replay:
        fighter = json.loads((args.replay / "task.json").read_bytes())["fighter"]
        if args.fighter and args.fighter != fighter:
            parser.error("The fighter must match the saved catalog")
        args.fighter = fighter
    elif not args.fighter:
        args.fighter = "Fox"
    args.out = args.out.resolve()
    args.out.mkdir(parents=True)
    if args.live or args.local is not None:
        url = None if args.live else f"http://127.0.0.1:{args.local}/api/public/v1"
        if args.cache:
            for file in args.cache.glob("*.dat"):
                ident = file.stem.split("-")[0]
                if ident.isdecimal():
                    (args.out / (ident + ".dat")).write_bytes(file.read_bytes())
        result = run(args.out, url, dict(fighter=args.fighter, live=args.live, posts=args.post or []))
        print(len(result["posts"]), "posts,", result["total"], "cards")
        if not result["posts"] or any(not p["files"] or any("error" in f for f in p["files"]) for p in result["posts"]):
            sys.exit("Some downloads failed, see result.json")
        return
    replay()


if __name__ == "__main__":
    main()
