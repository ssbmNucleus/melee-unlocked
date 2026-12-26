#!/usr/bin/env python3
# Runs two hidden Source Port instances through one peer-to-peer rollback match and checks they agree.
# SPDX-License-Identifier: GPL-2.0-or-later
"""Starts two Source Port instances, each with --p2p-* options that
describe the same match, lets them play it on the loopback interface and compares what they report.

    python tools/p2p_pair.py                                   # Fox against Marth, Final Destination
    python tools/p2p_pair.py --lag-ms 40 --jitter-ms 5 --loss 1
    python tools/p2p_pair.py --chars 2/0:9/1 --stage 32 --seed 1234abcd --frames 6000
    python tools/p2p_pair.py --slippi-direct --engines <exe> --scripts <p1>,<p2>

Use --slippi-direct as the first argument to run a two-player Slippi pair through local peering
instead. That mode takes online_quad.py arguments and keeps the agent-copy account lock on. Its
PASS needs the fighters drawn too, by the same MIN_DRAW_SHARE rule (online_quad.direct_draws_ok).

Slot 0 listens on --base-port and slot 1 on the next port. With any of --lag-ms, --jitter-ms,
--loss, --reorder or --dup, each game dials tools/net_fault_proxy.py instead (two more ports), which
damages the traffic between them in a repeatable way.

PASS needs, on both sides: the handshake done and the match started, more than 0 checksums compared
with 0 mismatched, no DESYNC and no crash line, each player's fighter model drawn at least
MIN_DRAW_SHARE times per match frame (the game's per-port count, logged when the match is over; a
build from before the count fails here), a result file written, and the two result files
holding the same descriptor digest and the same input transcript digest. A transcript keeps growing
after the game's end, until its instance stops, so two transcripts can end a frame or so apart (a
lossy link loses the last pads); then the agreement the games judged themselves stands in for the
digests: see transcripts_agree.

The Source Port game exits at the end of the first match.
"""
import argparse
import os
import re
import subprocess
import sys
import time
from contextlib import ExitStack
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from agent_launch import COVERAGE_TIMEOUT_FACTOR, finish_when, launch_agent, run_path
from game_lock import game_lock
from melee_iso import require_iso

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_EXE = "build-release-080-ns/port/Release/melee_source.exe"
DEFAULT_SCRIPT = "port/scripts/p2p_bot.txt"
# The fewest model draws per match frame each player's fighter must get. The game counts one per
# render pass that draws the model: the default bot match gets about 2.6 a frame per fighter (none
# while it is KO'd or off screen, twice that for Ice Climbers), and a game that hides the fighters
# online gets 0 (issue 82).
MIN_DRAW_SHARE = 0.25


def parse_log(path):
    # "games": one entry per game end line, in order (the session's counters start over with each game).
    # "draws": one entry per match over, in order: the frame it was over on and the model draws per port.
    r = {"connected": False, "handshake": False, "started": False, "compared": 0, "mismatched": 0, "agree_frame": 0,
         "desync": [], "errors": [], "waits": 0, "stalls": 0, "ended": False, "result_written": False, "crash": "",
         "starts": 0, "results_written": 0, "games": [], "draws": []}
    try:
        lines = open(path, errors="replace").read().splitlines()
    except OSError:
        return r
    over_frame = 0
    for line in lines:
        m = re.search(r"online: match over at frame (\d+)", line)
        if m:
            over_frame = int(m.group(1))
        m = re.search(r"online: fighter model draws by port: (\d+) (\d+) (\d+) (\d+)", line)
        if m:
            r["draws"].append({"frame": over_frame, "ports": [int(v) for v in m.groups()]})
        if "p2p: connected to" in line:
            r["connected"] = True
        elif re.search(r"p2p: (mu_net: )?handshake done", line):
            r["handshake"] = True
        elif re.search(r"p2p: (mu_net: )?match starts", line):
            r["started"] = True
            r["starts"] += 1
        elif "p2p: result file written" in line:
            r["result_written"] = True
            r["results_written"] += 1
        elif "p2p: failed" in line or re.search(r"p2p: (mu_net: )?session failed", line) or "p2p: the session did not start" in line \
                or "p2p: no match was made" in line or "p2p: identity file" in line:
            r["errors"].append(line.strip())
        if "DESYNC" in line:
            r["desync"].append(line.strip())
        if "game crash" in line or line.startswith("CRASH:"):
            r["crash"] = line.strip()
        m = re.search(r"checksums agree through frame (\d+) \((\d+) compared, (\d+) mismatched\)", line)
        if m:
            r["agree_frame"] = int(m.group(1))
            r["compared"] = max(r["compared"], int(m.group(2)))
            r["mismatched"] = max(r["mismatched"], int(m.group(3)))
        # The totals at the game's end: the agreement line above is only printed every 20 comparisons.
        m = re.search(r"p2p: game end: (\d+) input frames confirmed, (\d+) waits, (\d+) frames stalled, "
                      r"(\d+) checksums compared, (\d+) mismatched", line)
        if m:
            r["ended"] = True
            r["waits"], r["stalls"] = int(m.group(2)), int(m.group(3))
            r["compared"] = max(r["compared"], int(m.group(4)))
            r["mismatched"] = max(r["mismatched"], int(m.group(5)))
            r["games"].append({"frames": int(m.group(1)), "waits": int(m.group(2)), "stalls": int(m.group(3)),
                               "compared": int(m.group(4)), "mismatched": int(m.group(5))})
    return r


def result_file(first, game):
    """The result file of game `game` beside the first game's file: result.json, result.g2.json, ..."""
    first = Path(first)
    return first if game <= 1 else first.with_name(f"{first.stem}.g{game}{first.suffix}")


def check_draws(r, ports, games, label):
    """This side's window drew each player's fighter: for every game, the model draws the game
    counted on each port in `ports` reach MIN_DRAW_SHARE per frame of the match.
    Prints one line per game and returns True when all of it holds."""
    ok = True
    for game in range(1, games + 1):
        entry = r["draws"][game - 1] if len(r["draws"]) >= game else None
        if entry is None:
            print(f"     {label} game {game}: no fighter model draw counts in the log "
                  "(the match did not end, or the build is older than the count)")
            ok = False
            continue
        frames = entry["frame"]
        counts = ", ".join(f"port {p} {entry['ports'][p]}" for p in ports)
        low = [p for p in ports if frames <= 0 or entry["ports"][p] < MIN_DRAW_SHARE * frames]
        print(f"     {label} game {game}: fighter model draws {counts} over {frames} frames"
              + (f": port {', '.join(map(str, low))} under {MIN_DRAW_SHARE} a frame, fighters NOT DRAWN" if low else ""))
        if low:
            ok = False
    return ok


def check_games(logs, firsts, games, labels=("P1", "P2")):
    """Every game of a session: both sides ended it with checksums compared and none mismatched, both
    wrote its result file, the two files agree, and no two games share a descriptor digest.
    Prints one line per game and returns True when all of it holds."""
    ok = True
    seen = {}
    print("\ngame  side  frames compared mismatched result  peer        descriptor        transcript")
    for game in range(1, games + 1):
        pair = []
        game_ends = []
        for i in range(2):
            ends = logs[i]["games"]
            end = ends[game - 1] if len(ends) >= game else None
            res = parse_result(result_file(firsts[i], game))
            pair.append(res)
            game_ends.append(end)
            print(f"{game:4}  {labels[i]:5} {end['frames'] if end else 0:6} {end['compared'] if end else 0:8} "
                  f"{end['mismatched'] if end else 0:10} {'yes' if res else 'no':6}  {(res['peer_agreement'] if res else '-'):10}  "
                  f"{(res['descriptor_digest'][:16] if res else '-'):16}  {(res['transcript_digest'][:16] if res else '-'):16}")
            if not end or end["compared"] == 0 or end["mismatched"] or not res:
                ok = False
        if all(pair):
            a, b = pair
            if not a["descriptor_digest"] or a["descriptor_digest"] != b["descriptor_digest"]:
                print(f"      game {game}: descriptor digest DIFFERENT")
                ok = False
            agree, line = transcripts_agree(a, b, game_ends)
            if not agree or a["transcript_frames"] != b["transcript_frames"]:
                print(f"      game {game}: {line}")
            if not agree:
                ok = False
            if any(p["peer_agreement"] == "mismatch" for p in pair):
                print(f"      game {game}: a side reports the other's inputs as different")
                ok = False
            if a["descriptor_digest"] in seen:
                print(f"      game {game}: the same descriptor digest as game {seen[a['descriptor_digest']]}")
                ok = False
            seen[a["descriptor_digest"]] = game
    for i in range(2):
        if len(logs[i]["games"]) > games:
            print(f"      {labels[i]} ended {len(logs[i]['games'])} games, {games} were asked for")
            ok = False
    return ok


def parse_result(path):
    """The fields of a result file this check reads, or None when the file is missing."""
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return None
    out = {}
    for key in ("descriptor_digest", "transcript_digest", "peer_agreement"):
        m = re.search(r'"%s"\s*:\s*"([^"]*)"' % key, text)
        out[key] = m.group(1) if m else ""
    for key in ("transcript_frames", "winner"):
        m = re.search(r'"%s"\s*:\s*(-?\d+)' % key, text)
        out[key] = int(m.group(1)) if m else -1
    m = re.search(r'"transcript_complete"\s*:\s*(true|false)', text)
    out["transcript_complete"] = bool(m) and m.group(1) == "true"
    return out


def transcripts_agree(a, b, ends):
    """Whether two result files say the two games played the same inputs, and the line that says so.
    `ends` holds each side's game end entry from its log (parse_log "games"), None where missing.

    A session goes on adding frames to its transcript after the game's end while the two games still
    trade pads (rollback_session.cpp: each side has to reach the other's count to compare), up to
    whenever its instance stops, so the two files can hold transcripts of different lengths (a lossy
    link loses the last pads). Two digests over the same frames must be equal. Over different frames
    they say nothing, and the comparison the games made at the game's end stands in: each side's
    digest through the other's game end count, which is the file's peer_agreement. Then neither side
    may report a mismatch, the side whose peer ended last must report a match (its comparison runs
    through the game's last confirmed frame), and both transcripts must be complete and reach that
    frame, so that only frames after the game's end differ."""
    fa, fb = a["transcript_frames"], b["transcript_frames"]
    da, db = a["transcript_digest"], b["transcript_digest"]
    if fa == fb:
        same = bool(da) and da == db
        return same, f"input transcript digest: {'same' if same else 'DIFFERENT'} ({da[:16] or 'none'} / {db[:16] or 'none'})"
    game_end = max((e["frames"] for e in ends if e), default=0)
    agreement = (a["peer_agreement"], b["peer_agreement"])
    complete = a["transcript_complete"] and b["transcript_complete"]
    through_end = any(agreement[i] == "match" and ends[1 - i] and ends[1 - i]["frames"] == game_end for i in (0, 1))
    ok = game_end > 0 and min(fa, fb) >= game_end and complete and "mismatch" not in agreement and through_end
    if ok:
        why = f"the frames after the game's end at {game_end}; the inputs through it agree ({agreement[0]} / {agreement[1]})"
    elif "mismatch" in agreement or not through_end:
        why = f"and the games did not confirm the inputs through the game's end ({agreement[0]} / {agreement[1]})"
    elif not complete:
        why = "and a transcript stopped before the game's end"
    else:
        why = f"and a transcript ends before the game's end at {game_end or '?'}"
    return ok, f"input transcript digest: {'over different frames' if ok else 'DIFFERENT'} ({fa} / {fb} frames, {why})"


def main():
    if sys.argv[1:2] == ["--slippi-direct"]:
        # Direct's local-peer unlock works with the account lock enforced by online_quad.
        cmd = [sys.executable, "-B", str(ROOT / "tools/online_quad.py"), "--players", "2", "--slippi-direct", *sys.argv[2:]]
        return subprocess.call(cmd)

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=DEFAULT_EXE, help="the melee_source.exe (default %(default)s)")
    ap.add_argument("--iso")
    ap.add_argument("--frames", type=int, default=0, help="retraces each instance runs before it exits (default 6000 per game)")
    ap.add_argument("--games", type=int, default=1, help="games played over the one connection (default %(default)s)")
    ap.add_argument("--finish-on-result", action="store_true",
                    help="exit after both peers finish and confirm their input transcripts")
    ap.add_argument("--chars", default="2/0:9/0", help="<id>[/<color>]:<id>[/<color>], external character ids (default Fox, Marth)")
    ap.add_argument("--skin", metavar="SIDE:SLOT",
                    help="select a CSS skin from p1 or p2's library, e.g. 1:20 (its retail color must match --chars)")
    ap.add_argument("--stage", default="32", help="external stage id (default 32, Final Destination)")
    ap.add_argument("--seed", default="5eed1234", help="hex")
    delay_options = ap.add_mutually_exclusive_group()
    delay_options.add_argument("--delay", type=int, default=2, help="override each player's delay (default %(default)s)")
    delay_options.add_argument("--use-input-delay-setting", action="store_true",
                               help="let each instance use its own Input delay setting")
    ap.add_argument("--base-port", type=int, default=41300, help="slot 0 listens here, slot 1 on the next port; the proxy takes the two after")
    ap.add_argument("--lag-ms", type=float, default=0.0, help="one-way delay")
    ap.add_argument("--jitter-ms", type=float, default=0.0)
    ap.add_argument("--loss", type=float, default=0.0, help="percent")
    ap.add_argument("--reorder", type=float, default=0.0, help="percent")
    ap.add_argument("--dup", type=float, default=0.0, help="percent")
    ap.add_argument("--fault-seed", type=int, default=1, help="seed of the proxy's faults")
    ap.add_argument("--script", default=DEFAULT_SCRIPT, help="input script passed to both (default %(default)s)")
    ap.add_argument("--no-script", action="store_true")
    ap.add_argument("--stagger", type=float, default=0.5, help="seconds between the two launches")
    ap.add_argument("--timeout", type=float, default=0, help="kill the instances after this many seconds (0: frames/40 + 60)")
    ap.add_argument("--out", default="reports/p2p-pair")
    ap.add_argument("--extra-p1", default="", help="more options for P1 only, one string split on spaces (a mod on one side)")
    ap.add_argument("--extra-p2", default="", help="more options for P2 only")
    ap.add_argument("--env-p1", action="append", default=[], metavar="NAME=VALUE",
                    help="an environment variable for P1 only (repeatable; a test switch on one side)")
    ap.add_argument("--env-p2", action="append", default=[], metavar="NAME=VALUE", help="the same for P2 only")
    ap.add_argument("--extra", nargs=argparse.REMAINDER, default=[], help="more options for both instances")
    args = ap.parse_args()
    skin_side = skin_slot = 0
    if args.skin:
        match = re.fullmatch(r"([12]):([0-9]{1,3})", args.skin)
        if not match or not 1 <= int(match[2]) <= 255:
            ap.error("--skin takes 1 or 2 for the side and 1 through 255 for the slot")
        skin_side, skin_slot = map(int, match.groups())
    if args.games < 1 or args.games > 127:
        sys.exit("--games takes 1 to 127")
    if args.finish_on_result and args.games != 1:
        ap.error("--finish-on-result requires one game")
    if args.frames <= 0:
        args.frames = 6000 * args.games

    exe = Path(args.exe)
    if not exe.is_absolute():
        exe = ROOT / exe
    if not exe.is_file():
        sys.exit(f"missing {exe}")
    iso = require_iso(args.iso, install=exe.parent).resolve()
    script = None
    if not args.no_script:
        script = Path(args.script)
        if not script.is_absolute():
            script = ROOT / script
        if not script.is_file():
            sys.exit(f"missing {script}")
    out = ROOT / args.out
    game_ports = [args.base_port, args.base_port + 1]
    faults = any(v > 0 for v in (args.lag_ms, args.jitter_ms, args.loss, args.reorder, args.dup))
    proxy_ports = [args.base_port + 2, args.base_port + 3]
    # What each game dials: the other game, or the proxy socket that faces this game.
    dial = proxy_ports if faults else [game_ports[1], game_ports[0]]
    timeout = args.timeout or args.frames / 40 + 60

    runs = []
    try:
        with ExitStack() as stack:
            # Both clients start together, with no other worktree's clients between them.
            stack.enter_context(game_lock(f"p2p_pair {args.chars} on UDP {game_ports[0]}"))
            if faults:
                proxy_path = run_path(out, "proxy.txt")
                proxy_path.parent.mkdir(parents=True, exist_ok=True)
                proxy_log = stack.enter_context(proxy_path.open("w"))
                proxy = stack.enter_context(subprocess.Popen(
                    [sys.executable, str(ROOT / "tools/net_fault_proxy.py"),
                     "--a-port", str(proxy_ports[0]), "--b-port", str(proxy_ports[1]),
                     "--a-game", f"127.0.0.1:{game_ports[0]}", "--b-game", f"127.0.0.1:{game_ports[1]}",
                     "--delay", str(args.lag_ms), "--jitter", str(args.jitter_ms), "--loss", str(args.loss),
                     "--reorder", str(args.reorder), "--dup", str(args.dup), "--seed", str(args.fault_seed),
                     "--duration", str((timeout + 10) * COVERAGE_TIMEOUT_FACTOR)],
                    cwd=ROOT, stdout=proxy_log, stderr=subprocess.STDOUT))
                stack.callback(proxy.terminate)
                print(f"proxy pid {proxy.pid}: ports {proxy_ports[0]} and {proxy_ports[1]}, lag {args.lag_ms} ms, jitter {args.jitter_ms} ms, "
                      f"loss {args.loss}%, reorder {args.reorder}%, dup {args.dup}%")
                time.sleep(0.3)   # its sockets are bound before the first game dials

            for i in range(2):
                d = run_path(out, f"p{i + 1}")
                card = run_path(d, "card")
                card.mkdir(parents=True, exist_ok=True)
                # A run only counts what it wrote itself.
                for stale in [d / "port.log", d / "log.txt", d / "result.json"] + list(d.glob("result.g*.json")):
                    stale.unlink(missing_ok=True)
                extra = ["--frames", str(args.frames), "--card-dir", str(card), "--replay-dir", str(d / "replays"),
                         "--p2p-port", str(game_ports[i]), "--p2p-peer", f"127.0.0.1:{dial[i]}", "--p2p-slot", str(i),
                         "--p2p-chars", args.chars, "--p2p-stage", args.stage, "--p2p-seed", args.seed,
                         "--p2p-identity", str(d / "identity.json"),
                         "--p2p-result", str(d / "result.json")]
                if not args.use_input_delay_setting:
                    extra += ["--p2p-delay", str(args.delay)]
                if args.games > 1:   # one game needs no option, and a build from before the option still runs
                    extra += ["--p2p-games", str(args.games)]
                if script:
                    extra += ["--script", str(script)]
                extra += (args.extra_p1 if i == 0 else args.extra_p2).split() + args.extra
                side_env = dict(os.environ, MELEE_NO_GC_ADAPTER="1")
                for item in (args.env_p1 if i == 0 else args.env_p2):
                    name, _, value = item.partition("=")
                    side_env[name] = value
                if i + 1 == skin_side:
                    side_env["MELEE_TEST_P2P_CSS_SKIN"] = str(skin_slot)
                run = stack.enter_context(launch_agent(exe, iso, d, timeout=timeout, cwd=exe.parent,
                                                       env=side_env, extra=extra, finish_on_request=args.finish_on_result))
                runs.append(run)
                print(f"P{i + 1} pid {run.process.pid} slot {i} UDP {game_ports[i]} -> 127.0.0.1:{dial[i]}")
                if i == 0:
                    time.sleep(args.stagger)
            if args.finish_on_result:
                # Fault scenarios verify successful rollback loads. The game reports those
                # totals when it leaves the match scene, after sending the game report.
                finish_when(runs, lambda logs: all(
                    "online: fighter model draws by port:" in log and "p2p: game end:" in log
                    and "the two games agree on the inputs through frame " in log
                    and (not faults or re.search(r"online: \d+ loads, \d+ captures, \d+ skips", log))
                    for log in logs))
            for i, run in enumerate(runs):
                run.wait()
                if run.timed_out:
                    print(f"P{i + 1} timed out (PID {run.process.pid})")
    except (OSError, ValueError) as error:
        ap.exit(2, f"p2p pair: {error}\n")

    ok = not any(run.timed_out for run in runs)
    results = []
    logs = []
    print("\nslot exit handshake started compared mismatched agree-frame waits stalled result frames peer")
    for i, run in enumerate(runs):
        d = run.run_dir
        r = parse_log(run.log_path)
        if not r["handshake"] and not r["errors"]:
            r = parse_log(d / "log.txt")   # a build that logs to its console only
        logs.append(r)
        res = parse_result(d / "result.json")
        results.append(res)
        print(f"P{i + 1}   {run.process.returncode:4} {str(r['handshake']):9} {str(r['started']):7} {r['compared']:8} {r['mismatched']:10} "
              f"{r['agree_frame']:11} {r['waits']:5} {r['stalls']:7} {'yes' if res else 'no':6} "
              f"{res['transcript_frames'] if res else 0:6} {res['peer_agreement'] if res else '-'}")
        for line in r["desync"][:5] + r["errors"][:5]:
            print(f"     {line}")
        if r["crash"]:
            print(f"     {r['crash']}")
        if not r["handshake"] or not r["started"] or r["compared"] == 0 or r["mismatched"] or r["desync"] or r["crash"]:
            ok = False
        if not check_draws(r, range(len(args.chars.split(":"))), args.games, f"P{i + 1}"):
            ok = False
        if not res or not r["result_written"]:
            print("     no result file")
            ok = False
        if i + 1 == skin_side:
            port_log = d / "port.log"
            text = port_log.read_text(errors="replace") if port_log.is_file() else ""
            if f"CSS picked installed skin {skin_slot} " not in text or "its costume slot" not in text:
                print(f"     CSS skin {skin_slot} was not selected and served")
                ok = False
    if all(results):
        a, b = results
        same = bool(a["descriptor_digest"]) and a["descriptor_digest"] == b["descriptor_digest"]
        print(f"descriptor digest: {'same' if same else 'DIFFERENT'} "
              f"({a['descriptor_digest'][:16] or 'none'} / {b['descriptor_digest'][:16] or 'none'})")
        agree, line = transcripts_agree(a, b, [r["games"][0] if r["games"] else None for r in logs])
        print(line)
        if not same or not agree:
            ok = False
    if args.games > 1:
        if not check_games(logs, [run.run_dir / "result.json" for run in runs], args.games):
            ok = False
        for i, r in enumerate(logs):
            if r["starts"] != args.games:
                print(f"P{i + 1} started {r['starts']} games, {args.games} were asked for")
                ok = False
    print("\nPASS" if ok else "\nFAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
