"""Runs 2-4 hidden port instances through one online match on local peering and checks they agree.

Each instance gets --local-peer idx:port:127.0.0.1:port,... (every other player, in player-index
order), so they meet without Slippi's servers, with the player list, decider and addresses the
matchmaking server would have sent. The default starts a four-player Teams match without signing in.
Each slot can run a different engine:

    python tools/online_quad.py                                  # 4 x native, Teams
    python tools/online_quad.py --players 2 --lag-ms 40 --extra --online-test unranked

Reports per slot: connection, checksums compared/mismatched, DESYNC lines, rollbacks, online frames,
and each replay's teams flag, characters and teams (all slots must record the same match). With
--slippi-direct (a Direct pair, also what `p2p_pair.py --slippi-direct` runs), PASS also needs each
window to have drawn every player's fighter: p2p_pair.py's MIN_DRAW_SHARE model draws per match frame,
from the count the game logs when the match is over (issue 82).

For modes whose menu needs a signed-in player, use the menu-free --online-test with local peering.
Direct can use the menus through the --local-peer unlock.
The service addresses MELEE_TEST_MM_HOST, MELEE_TEST_MOD_BROWSER_API, and MELEE_TEST_LOBBY_API
default to dead loopback ports. Use a development build for these test switches.
"""
import argparse
import json
import os
import re
import shlex
import sys
import time
from contextlib import ExitStack
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from agent_launch import finish_when, launch_agent, run_path, wait_for_log_line
from game_lock import game_lock
from melee_iso import require_iso
from p2p_pair import check_draws, parse_log as parse_draw_log

ROOT = Path(__file__).resolve().parents[1]
ENGINES = {
    "native": ROOT / "build-sourceport-slippi/port/Release/melee_source.exe",
}
DEFAULT_SCRIPT = "port/scripts/early_inputs_bot.txt"
CODE_HISTORY = '[\n  {\n    "connectCode": "PEER#001",\n    "lastPlayed": ""\n  }\n]'
# The made-up accounts the slots sign in as (never a real one).
PEOPLE = [("Ana", "ANA#101", "quadana"), ("Ben", "BEN#202", "quadben"),
          ("Cal", "CAL#303", "quadcal"), ("Dee", "DEE#404", "quaddee")]


def parse_log(path):
    r = {"connected": False, "local": "", "compared": 0, "mismatched": 0, "desync": [], "rollbacks": 0,
         "last_frame": 0, "agree_frame": 0, "errors": [], "setup": "", "auto_lcancel": [],
         "offline_code_write": [], "bind_failed": False}
    try:
        lines = open(path, errors="replace").read().splitlines()
    except OSError:
        return r
    for line in lines:
        if "online connection successful" in line:
            r["connected"] = True
        elif "local peer test:" in line:
            r["local"] = line.split("local peer test:", 1)[1].strip()
        elif "match setup " in line:
            r["setup"] = line.split("match setup ", 1)[1].strip()
        elif "slippi: match Auto L-cancel " in line:
            r["auto_lcancel"].append(line.rsplit(" ", 1)[-1])
        elif "codes-test: offline code " in line:
            r["offline_code_write"].append(line.split("codes-test: offline code ", 1)[1])
        elif "DESYNC" in line:
            r["desync"].append(line.strip())
        elif "game crash" in line or line.startswith("CRASH:"):
            r["crash"] = line.strip()
        elif "cannot create ENet client" in line:
            r["bind_failed"] = True
            r["errors"].append(line.strip())
        elif "Could not connect" in line or "online connection failed" in line or "force-disconnecting" in line:
            r["errors"].append(line.strip())
        m = re.search(r"checksums agree through frame (\d+) \((\d+) compared, (\d+) mismatched\)", line)
        if m:
            r["agree_frame"], r["compared"], r["mismatched"] = int(m.group(1)), int(m.group(2)), int(m.group(3))
        m = re.search(r"online frame (\d+) wall [\d.]+ s retrace \d+ rollbacks (\d+)", line)
        if m:
            r["last_frame"], r["rollbacks"] = int(m.group(1)), int(m.group(2))
    r["mismatched"] = max(r["mismatched"], len(r["desync"]))
    return r


def direct_draws_ok(d, players, label):
    """A Direct slot's window drew every player's fighter in its match: p2p_pair.check_draws on the
    game's log (port.log; log.txt, its console, for a build that logs there only). Prints its line."""
    r = parse_draw_log(d / "port.log")
    if not r["draws"]:
        r = parse_draw_log(d / "log.txt")
    return check_draws(r, range(players), 1, label)


def parse_slp(path):
    """Game Start of a .slp: (is_teams, [(port, char, team) for occupied slots], stage)."""
    data = path.read_bytes()
    raw = data.find(b"raw[$U#l")
    if raw < 0:
        return None
    pos = raw + 12
    if data[pos] != 0x35:
        return None
    sizes = {}
    n = data[pos + 1]
    for i in range(pos + 2, pos + 1 + n, 3):
        sizes[data[i]] = int.from_bytes(data[i + 1:i + 3], "big")
    pos += 1 + n
    if data[pos] != 0x36:
        return None
    block = data[pos + 5:pos + 5 + 312]
    players = []
    for i in range(4):
        base = 0x60 + 0x24 * i
        if block[base + 1] != 3:
            players.append((i + 1, block[base], block[base + 9]))
    return block[0x8] != 0, players, int.from_bytes(block[0xE:0x10], "big")


def direct_games_done(logs, games, *, replays=False):
    return all(log.count("online: match over at frame ") >= games
               and log.count("online: game report sent: game ") >= games
               and (not replays or log.count("replay: recording written to ") >= games) for log in logs)


def main(argv=None, *, environ=None, ready=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--players", type=int, choices=[2, 3, 4], help="default: 4, or 2 with --slippi-direct")
    ap.add_argument("--engines", default="native", help="native or an executable path, one or comma-separated per slot")
    ap.add_argument("--scripts", help="one or comma-separated per slot (default: the test match's pad script)")
    ap.add_argument("--slippi-direct", action="store_true", help="default to booting Direct when no scripts or mode are supplied")
    # Lobby Direct at boot (--lobby-direct CODE --lobby-character N per slot, through QUAD_SLOT<i>_EXTRA):
    # the game's own driver takes the match from the main menu, and a script would fight it.
    ap.add_argument("--no-script", action="store_true", help="run the slots without input scripts")
    ap.add_argument("--frames", type=int, default=4200)
    ap.add_argument("--base-port", type=int, default=41200, help="slot i listens on base+i (keep clear of 41100/41101)")
    ap.add_argument("--lag-ms", type=int, default=0, help="MELEE_NET_LAG_MS for every slot")
    ap.add_argument("--stagger", type=float, default=0.5, help="seconds between launches")
    ap.add_argument("--wait-for-p1", help="start the other slots after this line appears in P1's log")
    ap.add_argument("--timeout", type=float, default=0, help="kill the slots after this many seconds (0: frames/40 + 60)")
    ap.add_argument("--expect-auto-lcancel", choices=("on", "off"),
                    help="require every slot to log this match Auto L-cancel verdict")
    ap.add_argument("--check-offline-code", action="store_true",
                    help="attempt an offline-only Codes write after connecting and require it to be refused")
    ap.add_argument("--out", default="reports/online-quad")
    ap.add_argument("--iso")
    for slot in range(1, 5):
        ap.add_argument(f"--extra-p{slot}", default="", help=f"more options for player {slot} only")
    ap.add_argument("--extra", nargs=argparse.REMAINDER, default=[])
    args = ap.parse_args(argv)
    environ = os.environ if environ is None else environ
    n = args.players or (2 if args.slippi_direct else 4)

    def per_slot(value, default):
        items = [v.strip() for v in value.split(",")] if value else list(default)
        if len(items) == 1:
            items *= n
        if len(items) < n:
            sys.exit(f"need {n} values, got {len(items)}: {value}")
        return items[:n]

    engines = per_slot(args.engines, ["native"])
    exes = [ENGINES.get(e, Path(e)) for e in engines]
    scripts = per_slot(args.scripts, [DEFAULT_SCRIPT])
    for exe in exes:
        if not exe.is_file():
            sys.exit(f"missing {exe}")
    iso = require_iso(args.iso, install=exes[0].parent).resolve()
    ports = [args.base_port + i for i in range(n)]
    out = ROOT / args.out
    env = dict(environ, MELEE_NO_GC_ADAPTER="1")
    dead = args.base_port + 8
    env.setdefault("MELEE_TEST_MM_HOST", f"127.0.0.1:{dead}")
    env.setdefault("MELEE_TEST_MOD_BROWSER_API", f"http://127.0.0.1:{dead + 1}/api/public/v1")
    env.setdefault("MELEE_TEST_LOBBY_API", f"http://127.0.0.1:{dead + 2}")
    if args.lag_ms > 0:
        env["MELEE_NET_LAG_MS"] = str(args.lag_ms)
    else:
        env.pop("MELEE_NET_LAG_MS", None)

    runs = []
    timeout = args.timeout or args.frames / 40 + 60
    per_player_extra = [shlex.split(getattr(args, f"extra_p{i + 1}")) for i in range(n)]
    try:
        with ExitStack() as stack:
            stack.enter_context(game_lock(f"online_quad {n}p on UDP {args.base_port}"))
            for i in range(n):
                if i == 1 and args.wait_for_p1:
                    first = runs[0]
                    if not wait_for_log_line(first.log_path, args.wait_for_p1, min(timeout, 45), process=first.process):
                        print(f"P1 did not reach {args.wait_for_p1!r}", flush=True)
                        break
                    print(f"P1 ready: {args.wait_for_p1}", flush=True)
                d = run_path(out, f"p{i + 1}")
                user = run_path(d, "user")
                user.mkdir(parents=True, exist_ok=True)
                for f in d.rglob("*.slp"):
                    f.unlink()
                (d / "port.log").unlink(missing_ok=True)
                # Z accepts the suggested connect code. Local peering uses the made-up slot accounts.
                for name in ("teams-codes.json", "direct-codes.json"):
                    run_path(d, user / name).write_text(CODE_HISTORY)
                identity = run_path(d, user / "user.json")
                if not identity.is_file():
                    nm, code, uid = PEOPLE[i]
                    identity.write_text(json.dumps({"uid": uid.ljust(28, "0"), "playKey": "testkey-" + uid,
                                                    "connectCode": code, "displayName": nm, "latestVersion": ""}))
                remotes = ",".join(f"127.0.0.1:{p}" for j, p in enumerate(ports) if j != i)
                script = [] if args.no_script else ["--script", str((ROOT / scripts[i]).resolve())]
                extra = list(args.extra)
                slot_extra = environ.get(f"QUAD_SLOT{i}_EXTRA", "").split() + per_player_extra[i]
                if not args.scripts and (args.slippi_direct or not args.no_script) and "--online-test" not in extra + slot_extra:
                    extra += ["--online-test", "direct" if args.slippi_direct else "teams"]
                extra = ["--frames", str(args.frames), *script, "--replay-dir", str(d),
                         "--time-base", "1", "--local-peer", f"{i}:{ports[i]}:{remotes}", *extra, *slot_extra]
                slot_env = dict(env)
                # A value in QUAD_SLOT<i>_ENV may contain spaces. NAME= removes the key.
                for kv in re.split(r"\s+(?=[A-Za-z_][A-Za-z0-9_]*=)", environ.get(f"QUAD_SLOT{i}_ENV", "").strip()):
                    k, _, v = kv.partition("=")
                    if v:
                        slot_env[k] = v
                    elif k:
                        slot_env.pop(k, None)
                if args.check_offline_code:
                    slot_env["MELEE_TEST_CODES_WRITE"] = "1"
                # QUAD_SLOT<i>_CWD selects the working folder for per-slot Mods fixtures.
                cwd = environ.get(f"QUAD_SLOT{i}_CWD", str(ROOT))
                run = stack.enter_context(launch_agent(exes[i], iso, d, timeout=timeout, extra=extra,
                                                       env=slot_env, cwd=cwd, finish_on_request=ready is not None))
                runs.append(run)
                print(f"P{i + 1} pid {run.process.pid} {engines[i]} "
                      f"{'no script' if args.no_script else Path(scripts[i]).name} --local-peer {i}:{ports[i]}:{remotes}")
                time.sleep(args.stagger)
            finished = ready is None or (len(runs) == n and finish_when(runs, ready))
            if not finished:
                print("The pair reached its limit before the fixture's final event.")
            for i, run in enumerate(runs):
                run.wait()
                if run.timed_out:
                    print(f"P{i + 1} timed out (PID {run.process.pid})")
    except (OSError, ValueError) as error:
        ap.exit(2, f"online quad: {error}\n")

    ok = finished and len(runs) == n and not any(run.timed_out for run in runs)
    replays, setups = [], []
    print(f"\nslot engine  exit connected compared mismatched rollbacks online-frames")
    for i, run in enumerate(runs):
        d = run.run_dir
        r = parse_log(d / "log.txt")
        print(f"P{i + 1}   {engines[i]:7} {run.process.returncode:4} {str(r['connected']):9} {r['compared']:8} {r['mismatched']:10} "
              f"{r['rollbacks']:9} {r['last_frame']:6}")
        if r["local"]:
            print(f"     {r['local']}")
        if r["setup"]:
            print(f"     setup: {r['setup']}")
        if args.expect_auto_lcancel is not None:
            print(f"     match Auto L-cancel: {r['auto_lcancel'] or 'unlogged'} (expected {args.expect_auto_lcancel})")
            if not r["auto_lcancel"] or any(value != args.expect_auto_lcancel for value in r["auto_lcancel"]):
                ok = False
        if args.check_offline_code:
            print(f"     offline code write: {r['offline_code_write'] or 'unlogged'} (expected online 0 -> 0)")
            if r["offline_code_write"] != ["online 0 -> 0"]:
                ok = False
        setups.append(r["setup"])
        for line in r["desync"][:5] + r["errors"][:5]:
            print(f"     {line}")
        if not r["connected"] or r["mismatched"] or r["compared"] == 0 or r["bind_failed"]:
            ok = False
        # A slot that crashed fails the run even when every checksum it compared agreed (09-29: a
        # crash at online frame 83 still printed PASS).
        if r.get("crash"):
            print(f"     {r['crash']}")
            ok = False
        if ready is not None and run.process.returncode != 0:
            ok = False
        if args.slippi_direct and not direct_draws_ok(d, n, f"P{i + 1}"):
            ok = False
        slps = sorted(d.rglob("*.slp"), key=lambda f: f.stat().st_mtime)
        rep = parse_slp(slps[-1]) if slps else None
        replays.append(rep)
        if rep:
            teams, players, stage = rep
            desc = ", ".join(f"P{port} char {c} team {t}" for port, c, t in players)
            print(f"     replay {slps[-1].name}: teams={int(teams)} stage {stage}: {desc}")
    if any(s != setups[0] for s in setups) or not setups[0]:
        print("slots disagree on the match setup (or logged none)")
        ok = False
    # An added fighter is set up by content hash ("P2 char C:2078c187", docs/online-custom-content.md)
    # and each machine records its own id for it: compare those ports' replays without the id.
    custom = {int(p) for p in re.findall(r"P(\d) char C:", setups[0] or "")}
    def same_shape(rep):
        teams, players, stage = rep
        return teams, [(p, "C" if p in custom else c, t) for p, c, t in players], stage
    if replays and all(replays) and any(same_shape(r) != same_shape(replays[0]) for r in replays):
        print("replays disagree on the match setup")
        ok = False
    print("\nPASS" if ok else "\nFAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
