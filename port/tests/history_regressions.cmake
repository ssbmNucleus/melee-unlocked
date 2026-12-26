# Fixture-level regressions for the non-priority history audit.
foreach(case
    slow_frame_reports_are_throttled
    hud_keeps_roster_snapshot
    training_queue_notice_baselines
    item_switch_uses_css_names
    ranked_setup_dome_loops
    ranked_setup_move_sound
    legacy_mod_browser_refuses_install
    online_nameplate_fits_the_name
    ordinary_online_picks_stay_hidden)
  mu_fixture_test(history_${case}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/history_regressions_test.py" ${case})
endforeach()

foreach(case environment parallelism)
  mu_fixture_test(history_msvc_cache_${case}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/msvc_cache_props_test.py" ${case} --cmake "${CMAKE_COMMAND}")
endforeach()
