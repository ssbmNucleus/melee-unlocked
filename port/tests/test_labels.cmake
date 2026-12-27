
# Test labels and skips for every directory that registers tests (included once, from the top level).
#
#   quick  needs only the test build: no game run, no disc, each under about 10 s.
#   game   starts the built melee_source.exe or reads a real disc (MELEE_TEST_ISO).
#   slow   the rest: long programs, and programs built only on request (port_slippi_*).
# python tools/run_tests.py quick|game|slow|all runs one label in both build folders
# (docs/build-source-port.md, "Running the tests").
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME mu_game_batch_required COMMAND "${Python3_EXECUTABLE}" -B
  "${PROJECT_SOURCE_DIR}/tools/game_opt_in.py")
set_tests_properties(mu_game_batch_required PROPERTIES FIXTURES_SETUP mu_game_batch LABELS batch_guard)
# mu_fixture_test's archives declare a DEPFILE with absolute paths. CMake transforms it for Ninja
# under CMP0116 NEW; the host's cmake_minimum_required(3.15) left the policy unset and every
# configure warned. A function keeps the policies in force where it is defined, so this covers its
# calls from port/ as well.
if(POLICY CMP0116)
  cmake_policy(SET CMP0116 NEW)
endif()

set(MU_GAME_TESTS source_card_roundtrip source_plugin_approval source_print_info source_replay_refusal
  source_match_digest source_widescreen_digest source_widescreen_scenes source_agent_user_dir source_p2p_pair
  source_skin_rematch source_crash_report port_real_disc_vanilla)
# CLI and pure disc checks can run beside one client test or a loopback pair.
set(MU_GAME_NO_CLIENT_TESTS source_plugin_approval source_print_info source_card_roundtrip
  port_effect_slots_real port_effect_check_real port_stage_putback_real port_real_disc_vanilla
  port_skin_read_retry port_skin_extra_teams port_project_costumes)
set(MU_SLOW_TESTS port_native_savestate port_gpu_resources)

# Two isolated, single-client lanes for the laptop. Allow only unpaced, headless fixtures
# with separate run directories. Loopback pairs, paced scripts, and window/capture checks
# keep both locks even when the laptop opts in.
option(MU_PARALLEL_GAME_TESTS "Run independent headless game tests in two lanes" OFF)
set(MU_GAME_HEADLESS_A source_menu_archive_gates source_plugin_fighter_replay
  source_squad_palette source_stage_skin_behavior)
set(MU_GAME_HEADLESS_B source_widescreen_digest source_match_digest source_boot_match
  source_new_stage_stage source_new_stage_sudden source_new_stage_replay)

# The pace of every game-tier test that starts a client. The registration decides it, by what the
# test is about, and CTest hands it to the test in MU_GAME_PACE (port/tests/game_pace.py).
#   real        60 Hz, including networked play and checks about wall-clock timing.
#   scaled:<k>  offline scripted checks with the frame pacer running k times faster.
#   unpaced     every client it starts already runs --fast or is a one-shot.
# `python tools/run_tests.py game --slow` runs every scaled test at 60 Hz again (MU_GAME_SLOW=1).
# A game test that starts a client and has no line here stops the configure.
function(mu_game_pace pace)
  if(NOT pace MATCHES "^(real|unpaced|scaled:[0-9.]+)$")
    message(FATAL_ERROR "mu_game_pace: expected real, unpaced or scaled:<k>, got ${pace}")
  endif()
  foreach(test IN LISTS ARGN)
    set_property(GLOBAL PROPERTY MU_GAME_PACE_${test} "${pace}")
  endforeach()
endfunction()
mu_game_pace(real source_crash_report source_hidden_fullscreen source_live_replay_seek source_clean_replay_takeover source_vs_codes)
mu_game_pace(real source_p2p_pair source_p2p_pair_delayed source_chat_pair source_training_connected source_rotation_room source_plugin_pair_native
  source_rotation_three source_rotation_three_http source_rotation_room_http source_plugin_pair_delayed source_skin_rematch source_replay_save_rematch
  source_data_fighter_online source_data_fighter_teams source_project_costumes_direct
  source_menu_archive_online source_menu_parts_direct source_offline_form source_new_stage_direct source_shield_hud_color)
mu_game_pace(scaled:6 source_new_stage_gallery)
mu_game_pace(scaled:2.5 source_menu_archive_gallery source_effect_parts_gallery)
mu_game_pace(scaled:2 source_new_stage_pages source_css_shield_picker)
mu_game_pace(scaled:3 source_fighter_install_launch)
mu_game_pace(real source_menu_followups source_vulkan_recovery)
mu_game_pace(real source_effect_owner_pair source_effect_peer_gate source_effect_start_hold source_effect_patch_pair source_effect_editor_pair)
mu_game_pace(unpaced source_effect_owner_draw source_effect_editor_gallery)
mu_game_pace(unpaced source_widescreen_scenes source_vulkan_cold_start)
mu_game_pace(unpaced source_replay_refusal source_match_digest source_widescreen_digest source_agent_user_dir source_stage_skin_behavior
  source_boot_match source_tmce_lcancel source_training_slalom source_squad_palette source_plugin_fighter_replay source_new_stage_stage
  source_new_stage_sudden source_new_stage_replay source_menu_archive_gates)
find_program(MU_FIXTURE_CXX NAMES g++ c++ clang++ HINTS "${MELEE_MINGW_ROOT}/bin" "C:/toolchains/mingw64/bin")
find_program(MU_FIXTURE_CC NAMES gcc cc clang HINTS "${MELEE_MINGW_ROOT}/bin" "C:/toolchains/mingw64/bin")


# Source extraction remains in the fixture driver. The build owns one archive
# per registration, with a depfile for both the Python reader and the compiler.
add_custom_target(mu_quick_compiler_fixtures ALL)
function(mu_fixture_test name script)
  add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}" -B "${script}" ${ARGN})
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
  if(name STREQUAL "port_results_sjis_labels")
    if(NOT MU_FIXTURE_CC)
      return()
    endif()
  elseif(NOT MU_FIXTURE_CXX)
    return()
  endif()
  set(env)
  if(WIN32)
    set(static " -static")
  endif()
  if(MU_FIXTURE_CXX)
    list(APPEND env "CXX=\"${MU_FIXTURE_CXX}\"${static}")
  endif()
  if(MU_FIXTURE_CC)
    list(APPEND env "CC=\"${MU_FIXTURE_CC}\"${static}")
  endif()
  if(CMAKE_VERSION VERSION_LESS 3.21 AND NOT CMAKE_GENERATOR MATCHES "Ninja")
    set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT ${env})
    return()
  endif()
  set(compilers)
  foreach(compiler MU_FIXTURE_CXX MU_FIXTURE_CC)
    if(${compiler})
      list(APPEND compilers "${${compiler}}")
    endif()
  endforeach()
  set(archive "${CMAKE_CURRENT_BINARY_DIR}/quick-fixtures/${name}.zip")
  set(depfile "${CMAKE_CURRENT_BINARY_DIR}/quick-fixtures/${name}.d")
  set(driver "${PROJECT_SOURCE_DIR}/tools/build_quick_fixture.py")
  add_custom_command(OUTPUT "${archive}"
    COMMAND "${CMAKE_COMMAND}" -E env ${env} "${Python3_EXECUTABLE}" -B "${driver}"
      "${archive}" "${depfile}" "${script}" ${ARGN}
    DEPENDS "${driver}" "${script}" "${PROJECT_SOURCE_DIR}/port/tests/fixture_compiler.py"
      ${compilers}
    DEPFILE "${depfile}"
    VERBATIM)
  add_custom_target(${name}_fixture DEPENDS "${archive}")
  add_dependencies(mu_quick_compiler_fixtures ${name}_fixture)
  set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT ${env} "MU_QUICK_FIXTURE_ARCHIVE=${archive}")
endfunction()

# A test program that is built only on request: a missing program is a skip, not a failure. The
# port_slippi_* tests are slow, never quick: a quick run has no skip that hides a missing program.
function(mu_built_test name target)
  add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/port/tests/run_if_built.py"
    "$<TARGET_FILE:${target}>" ${target} ${ARGN})
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
  if(name MATCHES "^port_slippi_")
    set_property(TEST ${name} APPEND PROPERTY LABELS slow)
  endif()
endfunction()

function(mu_label_tests)
  get_property(tests DIRECTORY PROPERTY TESTS)
  foreach(test IN LISTS tests)
    get_property(labels TEST ${test} PROPERTY LABELS)
    if(test IN_LIST MU_GAME_TESTS)
      set_property(TEST ${test} APPEND PROPERTY LABELS game)
      list(APPEND labels game)
    elseif(test IN_LIST MU_SLOW_TESTS)
      set_property(TEST ${test} APPEND PROPERTY LABELS slow)
    elseif(NOT labels)
      set_property(TEST ${test} APPEND PROPERTY LABELS quick)
    endif()
    if("game" IN_LIST labels)
      set_property(TEST ${test} APPEND PROPERTY FIXTURES_REQUIRED mu_game_batch)
    endif()
    if("game" IN_LIST labels AND NOT test IN_LIST MU_GAME_NO_CLIENT_TESTS)
      get_property(pace GLOBAL PROPERTY MU_GAME_PACE_${test})
      if(NOT pace)
        message(FATAL_ERROR "${test} starts a game client and has no pace: add it to a mu_game_pace() "
          "line in port/tests/test_labels.cmake (real, scaled:<k> or unpaced)")
      endif()
      if(MU_PARALLEL_GAME_TESTS AND pace STREQUAL "unpaced" AND test IN_LIST MU_GAME_HEADLESS_A)
        set_property(TEST ${test} APPEND PROPERTY RESOURCE_LOCK game_client)
      elseif(MU_PARALLEL_GAME_TESTS AND pace STREQUAL "unpaced" AND test IN_LIST MU_GAME_HEADLESS_B)
        set_property(TEST ${test} APPEND PROPERTY RESOURCE_LOCK game_client_2)
      else()
        set_property(TEST ${test} APPEND PROPERTY RESOURCE_LOCK game_client game_client_2)
      endif()
      set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT "MU_GAME_PACE=${pace}")
    endif()
  endforeach()
endfunction()

# At the end of this directory and of port/ (after any early return()).
macro(mu_label_tests_at_end)
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
    cmake_language(DEFER CALL mu_label_tests)
  endif()
endmacro()
mu_label_tests_at_end()
