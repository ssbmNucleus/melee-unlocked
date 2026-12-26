"""Exercise Codes on VS and online character select with scripted pads."""
import argparse
from pathlib import Path
import re
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from agent_launch import launch_agent  # noqa: E402
from game_launch import fresh_env, port_base, require_disc, shared_shader_dir, shared_sysgen_dir  # noqa: E402
CASES = {
    # The second stop moves the hand across the button edge in the cursor think that reads A.
    "back": ("16.8,24,0;19,24,101", "100 A\n106\n", "scene: major 01 minor 00"),
    "rules": ("11,24,0;8,24,101", "100 A\n106\n", None),
    "start": ("-31,-2.5,0;-21,17,70;13.6,24,130",
              "40 A\n40 p=2 A\n46\n46 p=2\n75 p=2 sy=127\n90 p=2\n"
              "100 A\n100 p=2 A\n106\n106 p=2\n160 A\n160 p=2 START\n166\n166 p=2\n",
              "scene: major 02 minor 01"),
    # Pick Mario and take token 2 with Z. The cursor moves over Codes while the token is held.
    # On the press the Squad Strike fixture places the token over Marth for its placement check.
    "squad": ("-31,-2.5,0;-21,17,70;-10,17,120;13.6,23.1,170",
              "40 A\n46\n100 A\n106\n135 Z\n141\n170 A\n176\n", "squad: P1 token 2 put down on 9:0"),
}
PAGES = (
    ("Auto L-cancel", "L-cancel Flash", "Show Hitboxes", "Hitbox Priority Order",
     "Hitbox Angles", "Hitbox ID Colors"),
    ("HUD Transparency", "Center 2P HUD", "No Screen Shake"),
)
VS = "@scene 2:0\n0\n"
CSS = "@scene 8:0\n0\n"
CODES = "[options] Codes menu open"
OPTIONS = "[options] Options menu open"
OVERLAYS = "[options] Color Overlays menu open"
ONLINE_MODES = {
    "Direct": ("100 A\n106\n", {}),
    "Unranked": ("100 A\n106\n", {"MELEE_TEST_UNRANKED_CSS": "1"}),
    "Ranked": ("100 A\n106\n", {"MELEE_TEST_RANKED_CSS": "1"}),
    "Teams": ("75 sy=-80\n81\n100 A\n106\n135 sy=-80\n141\n155 sy=-80\n161\n180 A\n186\n", {"MELEE_TEST_TEAMS_CSS": "1"}),
}
# Cursor-origin coordinates independently chosen on the rendered brackets. BACK keeps the retail
# left and bottom thresholds. The old click on its leftmost chevron falls outside that retail area.
TARGETS = {
    "options-center": ("-5,22.5", "Options"),
    "options-left": ("-18.2,22.5", "Options"),
    "options-right": ("7.75,22.4", "Options"),
    "options-top": ("-5,23.65", "Options"),
    "options-bottom": ("-5,20.95", "Options"),
    "options-outside": ("-18.7,22.5", ""),
    "codes-center": ("12.3,22.5", "Codes"),
    "codes-left": ("8.5,22.4", "Codes"),
    "codes-review-left": ("10.49,23.3", "Codes"),
    "codes-right": ("15.85,22.4", "Codes"),
    "codes-top": ("12.3,23.65", "Codes"),
    "codes-bottom": ("12.3,20.95", "Codes"),
    "gap-between": ("8.1,22.4", ""),
    "gap-above": ("12.3,23.95", ""),
    "gap-below": ("12.3,20.65", ""),
    "back-chevron-outside-retail": ("17.29,22.6", ""),
    "back-chevron": ("17.4,22.6", "Back"),
    "back-center": ("22,23.3", "Back"),
    "back-bottom": ("22,22.05", "Back"),
    "back-below": ("22,21.95", ""),
}


def pulse(frame, buttons):
    return f"{frame} {buttons}\n{frame + 6}\n"


def press_sequence(frame, buttons):
    return "".join(pulse(frame + 16 * i, keys) for i, keys in enumerate(buttons.split()))


def screen_pixels(path, xs, ys):
    magic, size, maximum, data = path.read_bytes().split(b"\n", 3)
    assert (magic, size, maximum) == (b"P6", b"640 480", b"255")
    for y in ys:
        for x in xs:
            offset = 3 * (y * 640 + x)
            yield data[offset:offset + 3]


def rules_opened(path):
    # Custom Rules draws the selected Rules row across this rectangle in gold.
    return sum(r > 200 and g > 165 and b < 140
               for r, g, b in screen_pixels(path, range(125, 327), range(108, 137))) > 350


def codes_button_ink(path):
    # The native white "Codes" text stays in place on both visits to character select.
    return {i for i, pixel in enumerate(screen_pixels(path, range(440, 488), range(47, 64))) if min(pixel) > 215}


def run_game(exe, iso, dll, run, moves, inputs, *, frames=210, capture=0, online=False, **fixture):
    run.mkdir(parents=True, exist_ok=True)
    settings, script, log = (run / name for name in ("settings.ini", "script.txt", "port.log"))
    settings.write_text("show_hitboxes 1\ncommunity_codes E0000\n" if online else
                        "community_codes 2000000\n", encoding="ascii")
    script.write_text(inputs, encoding="ascii")
    port = port_base(80)
    env = fresh_env(MELEE_AGENT_COPY="1", MELEE_GAME_DLL=str(dll), MELEE_NO_GC_ADAPTER="1",
                    MELEE_TEST_CSS_HAND=moves, MELEE_TEST_MM_HOST=f"127.0.0.1:{port}",
                    MELEE_TEST_MOD_BROWSER_API=f"http://127.0.0.1:{port + 1}/api/public/v1",
                    MELEE_TEST_LOBBY_API=f"http://127.0.0.1:{port + 2}", **fixture)
    sysgen = shared_sysgen_dir(run / "sysgen")
    extra = ["--load-settings", "--pc-settings", "--script", str(script),
             "--card-dir", str(run / "card"),
             "--sysgen-data-dir", str(sysgen), "--replay-dir", str(run / "replays"),
             "--sys-dir", str(ROOT / "port/slippi_sys"), "--frames", str(frames)]
    if online:
        extra += ["--resume", "online", "--local-peer", f"0:{port + 3}:127.0.0.1:{port + 4}"]
    if capture:
        extra += ["--window", "640x480", "--capture", str(run / "screen.ppm"), "--capture-every", str(capture),
                  "--shader-cache", str(shared_shader_dir(run / "shaders"))]
    else:
        extra += ["--headless", "--fast"]
    with launch_agent(exe, iso, run, timeout=120, cwd=run, env=env, extra=extra) as game:
        status = game.wait()
        assert not game.timed_out and status == 0, f"{run.name} exited {status}: {(run / 'log.txt').read_text(errors='replace')[-2000:]}"
    return log.read_text(errors="replace")


def changed_rows(log):
    # These messages record the real result of changing the highlighted setting on both revisions.
    return tuple(re.findall(r"\[options\] ([^\r\n:]+)(?<! saved): (?:[A-Z][A-Z ]*|Off|Everywhere|Direct and Teams only|no change \(unavailable\))$", log, re.M))


def check(exe, iso, dll, root, input_only, pictures, modes, host_probe_dll):
    failures = []

    def expect(condition, name, actual=None):
        if condition:
            print(f"ok   {name}", flush=True)
        else:
            detail = f" (observed {actual})" if actual is not None else ""
            print(f"FAIL {name}{detail}", flush=True)
            failures.append(name)

    def run(name, moves, inputs, **kwargs):
        return run_game(exe, iso, dll, root / name, moves, inputs, **kwargs)

    for case, (moves, inputs, expected) in CASES.items():
        folder = root / case
        fixture = {"MELEE_TEST_SQUAD_HAND": "172:1:c9"} if case == "squad" else {}
        if case == "rules":
            # Sample until the highlighted row appears, by the end of the 210-frame run.
            for capture in folder.glob("screen_*.ppm"):
                capture.unlink()
        result = run(case, moves, VS + inputs, capture=8 if case == "rules" else 0, **fixture)
        happened = (expected in result if expected else
                    any(rules_opened(frame) for frame in sorted(folder.glob("screen_*.ppm"))))
        expect(happened and CODES not in result, f"{case}: intended action happened and Codes stayed closed")
    if input_only:
        return failures

    # Let the first character select finish loading its artwork before taking the
    # first capture. While Rules is open, the cursor script stops counting.
    result = run("rules-return", "1,24,0;13.6,24,260",
                 VS + pulse(160, "A") + pulse(285, "B") + pulse(415, "A"),
                 frames=485, capture=15)
    returning = root / "rules-return"
    check_name = "VS draws the Codes button and opens Codes after leaving Rules"
    try:
        before = codes_button_ink(returning / "screen_00150.ppm")
        after = codes_button_ink(returning / "screen_00360.ppm")
        saw_rules = any(rules_opened(returning / f"screen_{frame:05}.ppm") for frame in range(195, 286, 15))
        expect(saw_rules and len(before) > 100 and len(before & after) > 0.9 * len(before | after) and CODES in result,
               check_name)
    except FileNotFoundError as error:
        expect(False, check_name, f"missing capture {error.filename}")

    result = run("pages", "13.6,24,0", VS + pulse(70, "A") +
                 press_sequence(100, "DR DD DR DD DR DD DR DD DR DD DR DD DR R DR DD DR DD DR "
                                "DD A DR B A DR B DD DR B A DR"),
                 frames=620, capture=60 if pictures else 0)
    first, _, second = result.partition("[options] page 2 of ")
    first_rows, second_rows = changed_rows(first), changed_rows(second)
    expect("[options] page 1 of 2" in first and first_rows == PAGES[0] + PAGES[0][:1],
           "VS Codes page 1 has exactly the six L-cancel and hitbox rows", first_rows)
    expect(second_rows == PAGES[1] + ("L-cancel Success",) * 2 + PAGES[1][:1] * 2 and
           result.count(CODES) == 2 and result.count(OVERLAYS) == 2 and
           result.count("[options] page 2 of 2") == 4,
           "VS Codes page 2 opens Color Overlays and B returns to its row", second_rows)
    expect("[options] L-cancel Success: GREEN" in second and "[options] L-cancel Success: RED" in second,
           "VS Codes retains the selected overlay color after reopening the page")
    expect("[options] Show Hitboxes: ON" in result, "Show Hitboxes can be turned on offline")
    expect("[options] HUD Transparency: ON" in second, "HUD Transparency changes live from its display row")

    def online(name, moves, inputs, *, mode="Direct", duration=210, **kwargs):
        boot, fixture = ONLINE_MODES[mode]
        return run(name, moves, boot + CSS + inputs, frames=int(boot.splitlines()[-1]) + duration,
                   online=True, **fixture, **kwargs)

    for mode in modes:
        # Eight cursor stops fit in one CSS visit. Use its existing 60-frame log samples to
        # attribute each action to its own A press, even when a previous target misbehaved.
        targets = list(TARGETS.items())
        local = [case for case in targets if case[1][1] != "Back"]
        batches = [local[i:i + 8] for i in range(0, len(local), 8)]
        batches.extend([case] for case in targets if case[1][1] == "Back")
        errors = []
        for batch in batches:
            presses = [70 + 60 * i for i in range(len(batch))]
            moves = ";".join(f"{hand},{frame - 15 if i else 0}"
                             for i, ((_, (hand, _)), frame) in enumerate(zip(batch, presses)))
            inputs = "".join(pulse(frame, "A") + (pulse(frame + 20, "B") if target in ("Codes", "Options") else "")
                             for (_, (_, target)), frame in zip(batch, presses))
            result = online(f"{mode.lower()}/{batch[0][0]}", moves, inputs, mode=mode,
                            duration=presses[-1] + 45)
            scene = re.search(r"scene: major 08 minor 00 \(frame (\d+)\)", result)
            if scene is None:
                errors.append((batch[0][0], "no online CSS"))
                continue
            log_windows = re.split(r"^\[frame (\d+)\] gx:", result, flags=re.M)
            windows = dict(zip(map(int, log_windows[1::2]), log_windows[2::2]))
            for (name, (_, target)), frame in zip(batch, presses):
                action = windows.get((int(scene[1]) + frame) // 60 * 60)
                if action is None:
                    errors.append((name, 'missing frame sample'))
                    continue
                opened = (["Back"] * action.count("scene: major 01 minor 00") +
                          ["Codes"] * action.count(CODES) + ["Options"] * action.count(OPTIONS))
                if opened != ([target] if target else []):
                    errors.append((name, target or "no menu", opened or "no menu"))
        expect(not errors, f"{mode} BACK, Codes and Options edges and centers", errors)

    # Online Options opens on Chat, above Rank Display. Walk down to Opponents' skins, through
    # Items and Item Switch. After returning, walk past Squad Strike and press A again: the
    # cursor wraps to Chat. On the old menu that press opens the embedded Codes row. Walk on to
    # Opponents' skins and change it once more.
    result = online("online-options", "-5,22.5,0",
                    press_sequence(65, "A DD DD DR DD DR DD A B A DD DR DD A DD DD DR"),
                    duration=411, capture=60 if pictures else 0)
    rows = changed_rows(result)
    expect(rows == ("Opponents' skins", "Items", "Squad Strike", "Opponents' skins") and
           "[options] Item Switch opened" in result and CODES not in result and OVERLAYS not in result,
           "online Options has six working rows and wraps back to Chat", rows)

    result = online("item-switch-return", "-5,22.5,0;12.3,22.5,203",
                    press_sequence(65, "A DD DD DD DD A B") + pulse(233, "A"), duration=288)
    before, closed, after = result.partition("[options] Item Switch closed")
    expect(closed and "[options] Item Switch opened" in before and CODES in after and OPTIONS not in after,
           "online Codes opens after leaving Item Switch")

    inputs = press_sequence(65, "A DR DD DR DD DR DD DR DD DR DD DR DD DR R DR DD DR DD DR DD A DD DR")
    result = online("online-pages", "12.3,22.5,0", inputs, duration=450,
                    capture=60 if pictures else 0)
    expect(CODES in result and OPTIONS not in result, "online character select opens Codes from its own button")
    if CODES not in result:
        # The old client exposes Codes as the last Direct Options row. Exercise its pages too.
        result = online("online-pages-via-options", "-5,22.5,0", press_sequence(65, "A DU A") +
                        press_sequence(130, "DR DD DR DD DR DD DR DD DR DD DR DD DR R DR DD DR DD DR DD DR"),
                        duration=480, capture=60 if pictures else 0)
    first, _, second = result.partition("[options] page 2 of ")
    first_rows, second_rows = changed_rows(first), changed_rows(second)
    expect("[options] page 1 of 2" in first and first_rows == PAGES[0] + PAGES[0][:1] and
           "[options] page 2 of 2" in result and second_rows == PAGES[1] + ("Color Overlays",) + PAGES[1][:1] and
           all(f"[options] {name}: OFF" in first for name in PAGES[0][2:]),
           "Direct can turn off every saved hitbox choice", (first_rows, second_rows))
    expect("[options] Color Overlays: no change (unavailable)" in second and OVERLAYS not in result,
           "online Codes shows Color Overlays but refuses to open it")

    for mode in modes:
        result = online(f"hitboxes-{mode.lower()}", "12.3,22.5,0",
                        press_sequence(65, "A DD DD DR DD DR DD DR DD DR"), mode=mode, duration=265)
        expected = "no change (unavailable)" if mode == "Ranked" else "OFF"
        expect(all(f"[options] {name}: {expected}" in result for name in PAGES[0][2:]),
               f"{mode} hitbox controls: {expected}", changed_rows(result))
        boot, fixture = ONLINE_MODES[mode]
        result = run_game(exe, iso, host_probe_dll, root / f"host-write-{mode}", "12.3,22.5,0", boot + CSS,
                          frames=int(boot.splitlines()[-1]) + 90, online=True, MELEE_TEST_CODES_WRITE="css", **fixture)
        expect("codes-test: offline code online 0 -> 0" in result, f"{mode} rejects offline-only sound")
        reply = "0 -> 0" if mode == "Ranked" else "1 -> 0"
        expect(f"codes-test: Show Hitboxes online {reply}" in result, f"{mode} host hitbox write: {reply}")

    result = online("chat-chord", "12.3,22.5,0", press_sequence(65, "A+DU DU B A"))
    expect(result.count(CODES) == 2 and result.count("[options] menu closed") == 1,
           "Codes opens on A plus D-pad Up and reopens after B with no chat behind it")
    result = online("chat-elsewhere", "-24,24,0;12.3,22.5,95", press_sequence(73, "DU") +
                    press_sequence(105, "A B A"))
    expect(result.count(CODES) == 1 and "[options] menu closed" not in result,
           "D-pad Up away from Codes still opens chat and blocks Codes until B")

    # The same chord on Options. Its D-pad Up moves off the Chat row, B closes it, and A reopens it
    # unless chat opened behind it on the first frame.
    for mode in [mode for mode in ("Direct", "Unranked") if mode in modes]:
        result = online(f"options-chat-chord-{mode.lower()}", "-5,22.5,0",
                        press_sequence(65, "A+DU DU B A"), mode=mode)
        expect(result.count(OPTIONS) == 2 and result.count("[options] menu closed") == 1,
               f"{mode} Options opens on A plus D-pad Up and reopens after B with no chat behind it")
    # D-pad Up held with the B that closes Options stays with the menu; the next press opens chat.
    result = online("options-close-chord", "-5,22.5,0", press_sequence(65, "A B+DU DU A"))
    expect(result.count(OPTIONS) == 1 and result.count("[options] menu closed") == 1,
           "B plus D-pad Up closes Options without chat, and D-pad Up then opens chat")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--out", type=Path, help="keep logs and capture the menus here")
    parser.add_argument("--input-only", action="store_true", help="run only the four original VS input checks")
    parser.add_argument("--online-modes", nargs="+", choices=ONLINE_MODES, default=tuple(ONLINE_MODES),
                        help="which online layouts to exercise (older builds lack the Unranked preview)")
    parser.add_argument("--host-probe-dll", type=Path, help="use a shared game fixture to compare host command replies")
    args = parser.parse_args()
    found = require_disc(args.exe)
    if not found:
        return 77
    exe, iso, dll = map(Path, found)
    host_probe_dll = args.host_probe_dll or dll
    with tempfile.TemporaryDirectory(prefix="mu_vs_codes_") as scratch:
        root = args.out.resolve() if args.out else Path(scratch)
        failures = check(exe, iso.resolve(), dll, root, args.input_only, bool(args.out),
                         args.online_modes, host_probe_dll.resolve())
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
