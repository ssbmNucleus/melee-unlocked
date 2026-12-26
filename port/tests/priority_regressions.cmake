# Priority fixes from the engine audit, driven against source-level fixtures without a game launch.
foreach(case
    sysgen_cross_volume
    adapter_preview_is_optional
    settings_rejects_recycled_pid
    d3d11_present_requests_restart
    knockback_keeps_positive_zero
    stage_points_stay_in_table
    public_match_logs_hide_connect_codes
    kirby_copies_clone_donor)
  mu_fixture_test(priority_${case}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/priority_regressions_test.py" ${case})
endforeach()
mu_fixture_test(priority_direct_auto_lcancel_deadline
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/item_switch_readiness_test.py" --direct-deadline)
