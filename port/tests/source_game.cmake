# Additional game fixtures that run against the full native host on either platform.
# One-shot CLI modes must exit with stdin closed and without opening a window or starting a match.
add_test(NAME source_print_info COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/print_info_test.py" "$<TARGET_FILE:melee_source>")
set_tests_properties(source_print_info PROPERTIES TIMEOUT 300)
add_test(NAME source_cli_options COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/print_info_test.py" "$<TARGET_FILE:melee_source>"
  --cli 1 $<BOOL:${MU_TEXTURE_PACKS}>)
set_tests_properties(source_cli_options PROPERTIES TIMEOUT 180)
set(startup_exit_target melee_source)
if(TARGET port_startup_probe)
  set(startup_exit_target port_startup_probe)
  set(startup_exit_trace trace)
  add_test(NAME source_cli_precedence COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_precedence_test.py" "$<TARGET_FILE:port_startup_probe>"
    1 $<BOOL:${MU_TEXTURE_PACKS}>)
  set_tests_properties(source_cli_precedence PROPERTIES TIMEOUT 120)
  if(MU_STAGE_SKINS)
    add_test(NAME source_stage_skin_behavior COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/stage_skin_behavior_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_stage_skin_behavior PROPERTIES LABELS game TIMEOUT 150 SKIP_RETURN_CODE 77)
  endif()
  add_test(NAME source_boot_match COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/boot_match_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_boot_match PROPERTIES LABELS game TIMEOUT 180 SKIP_RETURN_CODE 77)
endif()
add_test(NAME source_startup_exit_paths COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/startup_exit_paths_test.py" "$<TARGET_FILE:${startup_exit_target}>" ${startup_exit_trace})
set_tests_properties(source_startup_exit_paths PROPERTIES TIMEOUT 120)
if(WIN32)
  if(NOT NUCLEUS_PUBLIC_BUILD)
    add_test(NAME source_tmce_lcancel COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/tmce_lcancel_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_tmce_lcancel PROPERTIES LABELS game TIMEOUT 120 SKIP_RETURN_CODE 77)
    add_test(NAME source_data_fighter_online COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/data_fighter_online_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_data_fighter_online PROPERTIES LABELS game TIMEOUT 180 SKIP_RETURN_CODE 77)
    add_test(NAME source_data_fighter_teams COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/data_fighter_online_test.py" "$<TARGET_FILE:melee_source>" teams)
    set_tests_properties(source_data_fighter_teams PROPERTIES LABELS game TIMEOUT 180 SKIP_RETURN_CODE 77)
    add_test(NAME source_fighter_install_launch COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/fighter_install_launch_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_fighter_install_launch PROPERTIES LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  endif()
  foreach(plugin_pair_case native delayed)
    set(plugin_pair_options --plugins)
    if(plugin_pair_case STREQUAL "delayed")
      list(APPEND plugin_pair_options --delayed)
    endif()
    add_test(NAME source_plugin_pair_${plugin_pair_case} COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p_pair_test.py" "$<TARGET_FILE:melee_source>" ${plugin_pair_options})
    set_tests_properties(source_plugin_pair_${plugin_pair_case} PROPERTIES
      LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  endforeach()
  add_test(NAME source_hidden_fullscreen COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hidden_fullscreen_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_hidden_fullscreen PROPERTIES LABELS game TIMEOUT 90 SKIP_RETURN_CODE 77)
endif()
if(NOT NUCLEUS_PUBLIC_BUILD)
  add_test(NAME source_training_slalom COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/training_slalom_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_training_slalom PROPERTIES LABELS game TIMEOUT 90 SKIP_RETURN_CODE 77)
  add_test(NAME source_effect_parts_gallery COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_parts_game_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_effect_parts_gallery PROPERTIES LABELS game TIMEOUT 120 SKIP_RETURN_CODE 77)
  if(WIN32)
    foreach(editor_case gallery pair)
      add_test(NAME source_effect_editor_${editor_case} COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_editor_test.py" "$<TARGET_FILE:melee_source>" "${editor_case}")
      set_tests_properties(source_effect_editor_${editor_case} PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
    endforeach()
    foreach(effect_owner_case draw pair)
      add_test(NAME source_effect_owner_${effect_owner_case} COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_owner_test.py" "$<TARGET_FILE:melee_source>" "${effect_owner_case}")
      set_tests_properties(source_effect_owner_${effect_owner_case} PROPERTIES LABELS game TIMEOUT 520 SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME source_effect_start_hold COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_start_hold_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_effect_start_hold PROPERTIES LABELS game TIMEOUT 180 SKIP_RETURN_CODE 77)
    add_test(NAME source_effect_peer_gate COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_peer_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_effect_peer_gate PROPERTIES LABELS game TIMEOUT 120 SKIP_RETURN_CODE 77)
    add_test(NAME source_effect_patch_pair COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/effect_patch_pair_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_effect_patch_pair PROPERTIES LABELS game TIMEOUT 150 SKIP_RETURN_CODE 77)
  endif()
  add_test(NAME source_squad_palette COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/squad_palette_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_squad_palette PROPERTIES LABELS game TIMEOUT 90 SKIP_RETURN_CODE 77)
  add_test(NAME source_vs_codes COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/vs_codes_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_vs_codes PROPERTIES LABELS game TIMEOUT 500 SKIP_RETURN_CODE 77)
  add_test(NAME source_css_shield_picker COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/css_shield_picker_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_css_shield_picker PROPERTIES LABELS game TIMEOUT 700 SKIP_RETURN_CODE 77)
  if(WIN32)
    add_test(NAME source_shield_hud_color COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/shield_hud_color_test.py" $<TARGET_FILE:melee_source>)
    set_tests_properties(source_shield_hud_color PROPERTIES LABELS game TIMEOUT 600 SKIP_RETURN_CODE 77)
  endif()
endif()
if(NOT NUCLEUS_PUBLIC_BUILD)
  if(WIN32)
    add_test(NAME source_plugin_fighter_replay COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_fighter_replay_test.py" "$<TARGET_FILE:melee_source>")
    set_tests_properties(source_plugin_fighter_replay PROPERTIES LABELS game TIMEOUT 360 SKIP_RETURN_CODE 77)
  endif()
  if(MU_NEW_STAGES)
    add_test(NAME source_new_stage_pages COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/new_stage_behavior_test.py" "$<TARGET_FILE:melee_source>" pages)
    set_tests_properties(source_new_stage_pages PROPERTIES LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  foreach(new_stage_case gallery stage sudden direct replay)
    add_test(NAME source_new_stage_${new_stage_case} COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/new_stage_behavior_test.py" "$<TARGET_FILE:melee_source>" "${new_stage_case}"
      --compare "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/new_stage_baseline/${new_stage_case}.json")
    set_tests_properties(source_new_stage_${new_stage_case} PROPERTIES
      LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  endforeach()
  endif()
  if(MU_MENU_ARCHIVES)
    add_test(NAME source_menu_followups COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/menu_followups_test.py" "$<TARGET_FILE:melee_source>" "$<TARGET_FILE:port_menu_mods_test>")
    set_tests_properties(source_menu_followups PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
    foreach(menu_archive_case gallery gates online)
      add_test(NAME source_menu_archive_${menu_archive_case} COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/menu_archive_behavior_test.py" "$<TARGET_FILE:melee_source>" "${menu_archive_case}")
      set_tests_properties(source_menu_archive_${menu_archive_case} PROPERTIES
        LABELS game TIMEOUT 720 SKIP_RETURN_CODE 77)
    endforeach()
  endif()
  add_test(NAME source_skin_rematch COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/skin_rematch_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_skin_rematch PROPERTIES TIMEOUT 240 SKIP_RETURN_CODE 77)
  add_test(NAME source_live_replay_seek COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/live_replay_seek_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_live_replay_seek PROPERTIES LABELS game TIMEOUT 135 SKIP_RETURN_CODE 77)
  add_test(NAME source_clean_replay_takeover COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/clean_replay_takeover_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_clean_replay_takeover PROPERTIES LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  add_test(NAME source_replay_save_rematch COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_save_rematch_test.py" "$<TARGET_FILE:melee_source>")
  set_tests_properties(source_replay_save_rematch PROPERTIES LABELS game TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()
