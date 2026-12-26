"""Exercise resolved startup settings and option effects in the native fixture."""
import json
from pathlib import Path
import sys
import tempfile

from startup_exit_paths_test import launch


def check(exe, squad, texture_packs):
    with tempfile.TemporaryDirectory(prefix="cli_precedence_") as tmp:
        root = Path(tmp)

        def p(name):
            return str(root / name)

        (root / "empty.ini").write_text("discordon 0\n")
        (root / "input.txt").write_text("1 A\n")
        (root / "codes.ini").write_text("[Gecko]\n")
        saved = dict(discordon=0, volume=42, music=35, backend="d3d11", scale=3, aspect_ratio=1,
                     fullscreen=0, vsync=0, vsyncchoice=1, fodreflections=1,
                     ssaa=3, msaa=4, anisotropy=8,
                     flickerscan=1, fps=120, subframe=2, onlinedelay=5, quickchat=1)
        (root / "rich.ini").write_text("".join(f"{k} {v}\n" for k, v in saved.items()))

        (root / "wide.ini").write_text("discordon 0\naspect_ratio 5\n"
                                             "truewscustomw 21\ntruewscustomh 9\n")

        def probe(flags="", *, ini="empty.ini", hidden=True, exact=False, code=0, error="", **env):
            # @ names a fixture path, including in composite values such as sharp:@border.png.
            args = []
            for token in flags.split():
                prefix, marker, name = token.partition("@")
                args.append(prefix + p(name) if marker else token)
            own = ["--no-dialogs", "--settings-path", p(ini), "--log-file", p("run.log"), "--user-dir", p("user")]
            if hidden:
                own.append("--hidden")
            res = launch(exe, args if exact else own + args, root, MU_STARTUP_INSPECT="1", **env)
            assert res.returncode == code and error in res.stderr, (flags, res.returncode, res.stdout, res.stderr)
            if code == 0:
                # The async host logger can write before or after the probe's JSON line.
                prefix = "startup fixture: "
                records = [line.removeprefix(prefix) for line in res.stdout.splitlines() if line.startswith(prefix)]
                assert len(records) == 1, (flags, res.stdout, res.stderr)
                return json.loads(records[0])

        def expect(state, **wanted):
            for key, value in wanted.items():
                got = state[key]
                assert (abs(got - value) <= 1e-4 if isinstance(value, float) else
                        got == value and isinstance(got, bool) == isinstance(value, bool)), (key, got, value)

        # Nucleus app/backend/play/launch.py: build_command and settings_window_command.
        # The probe exits after parsing and validation, before opening a disc or window.
        for flags, settings_window in (
            ("""--iso @disc.iso --threaded-renderer --settings-path @empty.ini --sys-dir @sys
                --user-dir @user --sysgen-data-dir @data --card-dir @card --replay-dir @rep
                --log-file @run.log --shader-cache @sc --fighters-dir none --no-remember-iso --no-dialogs""", False),
            ("""--settings-window --settings-path @empty.ini --sys-dir @sys --user-dir @user
                --sysgen-data-dir @data --card-dir @card --replay-dir @rep --shader-cache @sc
                --log-file @run.log --no-dialogs""", True),
        ):
            expect(probe(flags, exact=True), settings_window_only=settings_window)

        expect(probe(), automated=True, hidden=True, headless=False, pc_settings=False, no_gc_adapter=True,
               threaded=False, fps_cap=60, subframe=0, volume=0, matchmaking_server_allowed=False, no_dialogs=True)
        expect(probe(hidden=False), automated=False, hidden=False, pc_settings=True, threaded=True, volume=70,
               fps_cap=-1, subframe=3, matchmaking_server_allowed=True, no_gc_adapter=False)
        expect(probe(hidden=False, MELEE_NO_GC_ADAPTER="1"), no_gc_adapter=True)
        expect(probe(ini="rich.ini"), volume=0, api=2, efb_scale=0, fullscreen=False, aspect=0, widescreen_aspect=0.0,
               gecko_lagless_fod=True, online_delay=2, chat_mode=0)
        expect(probe("--load-settings", ini="rich.ini"), load_settings=True, volume=42, music_volume=35,
               api=1, efb_scale=3, aspect=1, fullscreen=False, vsync=False, widescreen_aspect=0.0, fod_reflections=True, gecko_lagless_fod=False,
               ssaa=3, msaa=4, anisotropy=8,
               flicker_scan=True, fps_cap=120, subframe=4, online_delay=5, chat_mode=1)
        expect(probe("--load-settings --input-delay 1", ini="rich.ini"), online_delay=1)
        expect(probe("--online-delay 3 --offline-delay 9"), online_delay=9)
        expect(probe("--offline-delay 9 --input-delay 0"), online_delay=0)
        probe("--input-delay 0", hidden=False, code=2, error="Invalid input delay")
        expect(probe("--load-settings", ini="wide.ini"), aspect=5, widescreen_aspect=21 / 9)
        expect(probe("--load-settings --widescreen", ini="wide.ini"), aspect=2, widescreen_aspect=16 / 9)
        expect(probe("--load-settings --widescreen --aspect 16:10", ini="wide.ini"),
               aspect=3, widescreen_aspect=16 / 10)
        expect(probe("--load-settings --aspect native", ini="wide.ini"), aspect=0, widescreen_aspect=0.0)
        expect(probe("--window 2100x900 --aspect fill"), aspect=4, widescreen_aspect=21 / 9)
        expect(probe("--aspect 20:9"), aspect=5, custom_aspect_w=20, custom_aspect_h=9, widescreen_aspect=20 / 9)
        for invalid in ("stretch", "0:9", "21:101", "21:9extra", "9999999999999:9"):
            probe(f"--aspect {invalid}", code=2, error="--aspect <native")
        expect(probe(ini="rich.ini", hidden=False), volume=42, pc_settings=True, api=1)
        expect(probe("""
            --load-settings --volume 85 --music 60 --backend vulkan --scale 2 --aspect 16:10 --vsync
            --ssaa 2 --msaa 8 --anisotropy 16
            --fps 144 --frame-mode extrapolate --online-delay 3 --chat off --pc-settings""", ini="rich.ini"),
               volume=85, music_volume=60, api=2, efb_scale=2, aspect=3, vsync=True, vsync_auto=False,
               gecko_widescreen=True, widescreen_aspect=16 / 10,
               ssaa=2, msaa=8, anisotropy=16,
               fps_cap=144, subframe=1, online_delay=3, chat_mode=2, pc_settings=True)

        for removed in ("--dlss quality", "--dlss-mode 1", "--dlss-jitter-sign 1", "--frame-generation", "--reflex",
                        "--look 9", "--effects 1", "--lightweight 1", "--low-poly", "--true-widescreen"):
            probe(removed, code=2)

        textures = "--custom-textures" if texture_packs else ""
        video = probe(f"""
            --iso @disc.iso --frames 123 --fast --headless --threaded-renderer --fps unlocked
            --frame-mode interpolate --scale auto --window 800x600 --aspect fill --fullscreen --backend d3d12
            --vsync
            --flicker-scan --pin-phase 0.25 --frame-times @ft.csv --capture @cap.ppm --capture-frame 7
            --capture-every 3 --capture-burst 4 --capture-sim-frame 99 --dump @dmp --dump-frame 11 --shader-cache @sc
            --widescreen {textures} --border sharp:@b.png""")
        expect(video, iso=p("disc.iso"), frames=123, fast=True, headless=True, threaded=True, fps_requested=True,
               fps_cap=0, subframe=2, explicit_frame_mode=True, efb_scale=0, window_w=800, window_h=600,
               window_pinned=True, aspect=2, fullscreen=True, api=0,
               vsync=True, vsync_auto=False,
               flicker_scan=True, pin_phase=0.25, frame_times=p("ft.csv"), capture_path=p("cap.ppm"),
               capture_frame=7, capture_every=3, capture_burst=4, capture_sim_frame=99, dump_path=p("dmp"),
               dump_frame=11, shader_cache=p("sc"), shader_cache_shared=True, widescreen_aspect=16 / 9,
               gecko_widescreen=True, border_art=p("b.png"), border_edge=0)
        if texture_packs:
            expect(video, custom_textures=True)
        expect(probe("""
            -e @alt.iso --music 80 --no-music --aspect native --frame-mode authored --fps monitor"""),
               iso=p("alt.iso"), music_volume=0, aspect=0, subframe=3, fps_cap=-1)

        expect(probe("""
            --settings-window --settings-tab audio --settings-standby 1234 --settings-game-parent 5678
            --volume 55 --music-volume 45 --audio-dump @mix.wav --sys-dir @sys --sysgen-data-dir @sysgen
            --replay-dir @rep --replay-month-folders --compress-replays --replay @game.slp
            --card-dir @card --card-self-test @cardtest --fighters-dir none --vanilla-game
            --import-cosmetic @skin.zip --select-cosmetic c1 --deselect-cosmetic slot0 --enable-project-effects
            --restore-vanilla-cosmetics --cosmetic-status --check-effect @fx.dat --check-effects @fxdir --csv @fx.csv"""),
               settings_window_only=True, settings_standby=1234, settings_game_parent=5678, no_crash_dialog=True,
               volume=55, music_volume=45, audio_dump=p("mix.wav"), sys_dir=p("sys"), sysgen_data_dir=p("sysgen"),
               replay_dir=p("rep"), replay_month_folders=True, compress_replays=True, replay_arg=p("game.slp"),
               replay_requested=True, card_dir=p("card"), card_self_test_dir=p("cardtest"),
               fighters_dir="none", fighters_dir_set=True, vanilla_game=True, cosmetic_import=p("skin.zip"),
               cosmetic_select="c1", cosmetic_deselect="slot0", cosmetic_deselect_requested=True,
               cosmetic_enable_effects=True, cosmetic_restore=True, cosmetic_status=True,
               effect_check=p("fx.dat"), effects_check=p("fxdir"), effects_csv=p("fx.csv"))

        mode = "squad:2/0,20/0,9/0,1/0 --squad-test-invalid-lineup" if squad else "direct"
        online = probe(f"""
            --pal-stock-icons --language japanese --no-screen-shake --gecko-codes @codes.ini
            --cpu-training 1a2b --auto-lcancel --lcancel-indicator --lcancel-log @lc.csv
            --allow-matchmaking --online-delay 4 --resume online --lobby-direct ABCD#123 --lobby-character 20
            --chat direct --netplay-port 44209 --local-peer 0:44203:127.0.0.1:44204 --test-stage 31 --online-test {mode}
            --time-base 999 --rng-seed 0x1234 --state-digest @dig.csv --input-log @in.csv --trace-calls --quiet""")
        expect(online, gecko_pal_stock_icons=True, game_language=1, gecko_no_screen_shake=True, cpu_training=0x1A2B,
               lcancel_automatic=True, lcancel_indicator=True, allow_matchmaking=True, matchmaking_server_allowed=True,
               online_delay=4, resume_online=True, lobby_code="ABCD#123", lobby_character=20, chat_mode=1,
               netplay_forced_port=44209, local_peer_enabled=True, local_peer_index=0, local_peer_port=44203,
               local_peer_remotes=["127.0.0.1:44204"], local_peer_test_stage=31, online_test_arg=True,
               squad_test_invalid_lineup=squad, time_base=999, rng_seed=0x1234, rng_seed_set=True,
               state_digest=p("dig.csv"), input_log=p("in.csv"), trace_calls=True, quiet=True)
        expect(probe("""
            --p2p-port 44205 --p2p-peer 127.0.0.1:44206 --p2p-slot 1 --p2p-chars 2/0:20/1 --p2p-stage 31
            --p2p-seed deadbeef --p2p-delay 3 --p2p-identity @id.json --p2p-result @res.json --p2p-names A:B
            --p2p-connect-seconds 10 --p2p-games 2"""), p2p_requested=True)
        expect(probe("--boot-match --match 31:2:20 --script @input.txt"), boot_match=True, scripted=True)
        expect(probe("--vanilla-only --language english", MELEE_LAG_TEST="1"),
               vanilla_only=True, game_language=2, lag_test_env=False)
        expect(probe("--lag-test --load-settings"), lag_test_env=True)
        expect(probe("--test-stage 31 --local-peer 0:44203:127.0.0.1:44204"), local_peer_test_stage=31)
        expect(probe("--test-stage 32 --local-peer 0:44203:127.0.0.1:44204"), local_peer_test_stage=32)

        for flags, error in [
            ("--fps 120", "--fps requires explicit experimental --frame-mode"),
            ("--vanilla-only --gecko-codes @codes.ini", "--vanilla-only cannot be combined"),
            ("--vanilla-only --lag-test", "--vanilla-only cannot be combined"),
            ("--p2p-port 44205", "needs both --p2p-port and --p2p-peer"),
            ("--p2p-port 44205 --p2p-peer 127.0.0.1:44206 --replay @x.slp", "cannot be combined with --replay"),
            ("--test-stage 31", "--test-stage requires --local-peer"),
            ("--test-stage 0 --local-peer 0:44203:127.0.0.1:44204", "--test-stage requires"),
            ("--test-stage 999 --local-peer 0:44203:127.0.0.1:44204", "--test-stage requires"),
            ("--fighters-dir relative/dir", "--fighters-dir needs an absolute folder path"),
            ("--script @missing.txt --list-audio-devices", "cannot load input script"),
            ("--online-test invalid --online-test direct", "--online-test direct|unranked"),
        ]:
            probe(flags, code=1 if flags.startswith("--script ") else 2, error=error)


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve(), squad=sys.argv[2] == "1", texture_packs=sys.argv[3] == "1")
