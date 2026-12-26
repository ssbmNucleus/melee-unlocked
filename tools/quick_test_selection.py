"""Declared source inputs for Python quick registrations.

The result cache treats a trailing slash as a whole directory and :headers as
include files under that tree. quick_test_results records these with each pass.
"""

DECOMP = "sourceport/extern/melee/"

# A trailing slash is the whole directory, and :headers is include files only.
# When a fixture gains another source input, add it here.
HOST_HEADERS = ("port/runtime/:headers", "port/third_party/:headers", "port/tests/:headers")
GAME_HEADERS = ("sourceport/game/include/:headers", "sourceport/game/include_stub/:headers",
                DECOMP + ":headers", "port/runtime/abi/:headers")
SHIM = "sourceport/game/shim/"
MENU = DECOMP + "src/melee/mn/mnmain.c"
SLIPPI = ("port/runtime/hle/slippi_net.cpp", "port/runtime/hle/slippi_online.cpp")
ALL_NATIVE = ("port/", "sourceport/")
FIXTURE_INPUTS = {
    "port/tests/online_menu_test.py": HOST_HEADERS + GAME_HEADERS + (
        MENU, SHIM + "mu_slippi_menu.c", SHIM + "mu_slippi_css.c", SHIM + "mu_ranked_day.c",
        SHIM + "mu_ranked_day.h",
    ),
    "port/tests/results_sjis_labels_test.py": GAME_HEADERS + (DECOMP + "src/melee/gm/gmresult.c",),
    "port/tests/slippi_title_test.py": HOST_HEADERS + GAME_HEADERS + (MENU,),
    "port/tests/css_teams_skins_test.py": HOST_HEADERS + GAME_HEADERS + (
        DECOMP + "src/melee/mn/mncharsel.c", SHIM + "mu_slippi_css.c", SHIM + "mu_css_skins.c",
        SHIM + "mu_css_selector.c", SHIM + "mu_slippi_chat.c",
    ),
    "port/tests/slippi_agent_lock_test.py": HOST_HEADERS + ("port/app/", "port/runtime/hle/"),
    "port/tests/slippi_fallback_test.py": HOST_HEADERS + ("port/runtime/hle/slippi_net.cpp",
                                                        "port/tests/slippi_ticket_test.cpp",
                                                        "port/tests/slippi_pad_seat_test.cpp"),
    "port/tests/item_switch_readiness_test.py": HOST_HEADERS + GAME_HEADERS + SLIPPI,
    "port/tests/squad_build_capabilities_test.py": HOST_HEADERS + GAME_HEADERS + SLIPPI + (
        "port/mods/new_stage_provider.cpp",
    ),
    "port/tests/online_chat_lists_test.py": HOST_HEADERS + GAME_HEADERS + SLIPPI + (
        SHIM + "mu_ranked_set.c", SHIM + "mu_ranked_rank.c", SHIM + "mu_rank_text.h",
    ),
    "port/tests/raw_env_reads_test.py": ("port/", "sourceport/game/"),
    "port/tests/priority_regressions_test.py": HOST_HEADERS + GAME_HEADERS + SLIPPI + (
        "port/runtime/host/gc_adapter.cpp", "port/runtime/host/settings_window_instance.cpp",
        "port/runtime/gx/gx_d3d11.cpp", "port/runtime/gx/pc_settings_game_overlays.cpp",
        SHIM + "mu_math.c", SHIM + "mu_online.c",
        DECOMP + "src/melee/gr/ground.c", DECOMP + "src/melee/gr/types.h",
        DECOMP + "src/melee/ft/kinds/ftCommon/ftCo_ThrownKirby.c",
        DECOMP + "src/melee/ft/kinds/ftKirby/ftkirby.c",
    ),
    "port/tests/setjmp_done_test.py": (DECOMP, "sourceport/game/"),
    "port/tests/coin_flags_test.py": (DECOMP + "src/melee/it/itCharItems.h",),
    "port/tests/settings_merge_test.py": (),
    "port/tests/settings_interface_test.py": ("port/runtime/gx/", "port/runtime/host/", "port/mods/"),
    "port/tests/gecko_layout_test.py": ALL_NATIVE,
    "port/tests/cosmetic_import_diagnostic_test.py": ALL_NATIVE,
    "port/tests/nucleus_vault_diagnostic_test.py": ALL_NATIVE,
    "port/tests/stage_cosmetic_diagnostic_test.py": ALL_NATIVE,
    "port/tests/effect_cosmetic_diagnostic_test.py": ALL_NATIVE,
    "port/tests/companion_texture_diagnostic_test.py": ALL_NATIVE,
    "port/tests/menu_archive_host_test.py": ("port/tests/fixtures/",),
    "port/tests/run_if_built.py": (),
    "port/tests/expected_failure.py": (),
    "port/tests/agent_path_guard_test.py": (),
    "port/tests/print_info_test.py": ("port/runtime/host/cli_options.inc", "port/app/",
                                     "port/runtime/gx/settings_interface.cpp", "port/mac/full_launch.h"),
    "port/tests/cli_precedence_test.py": (),
    "port/tests/startup_exit_paths_test.py": ("port/app/main.cpp", "port/app/startup_early.cpp",
                                              "port/app/startup_parse.cpp", "port/app/startup_launch.cpp",
                                              "port/app/startup_cleanup.h"),
    "port/tests/linux_test_targets_test.py": (),
    "port/tests/agent_launch_test.py": (),
    "tools/test_digest_compare.py": (),
    "tools/test_fighter_digest.py": ALL_NATIVE,
    "tools/test_replay_validation.py": (),
    "tools/test_crash_report_text.py": (),
    "tools/test_slp_diff.py": (),
    "tools/disc_offset_audit.py": (DECOMP + "src/:headers", "sourceport/game/include/:headers"),
    "tools/check_collision_geometry.py": (),  # its real source file is a CTest argument
    "tools/gen_wire.py": ("port/runtime/abi/mu_wire.toml", "port/runtime/abi/mu_wire.gen.h"),
    "tools/check_wire_dispatch.py": ("port/app/", "port/runtime/", "port/mods/", "port/linux/"),
    "tools/tmce/prepare_src.py": (),
    "sourceport/tools/test_console_long_overlay.py": ALL_NATIVE,
    "sourceport/tools/test_check_game_image.py": ALL_NATIVE,
    "sourceport/tools/test_audio_ranges.py": ALL_NATIVE,
}
