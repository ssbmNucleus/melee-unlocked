# The game, built from source as a library the host runtime loads.
#
# A separate project because it needs GCC even when the host uses another compiler
# (see ../cmake/mingw-w64-x86_64.cmake). The host talks to it through one exported entry point and
# two tables of function pointers, so nothing here links against the host and the host links against
# nothing here.
cmake_minimum_required(VERSION 3.25)
project(melee_game C CXX)

enable_testing()
# Every test here needs only this build (no game run, no disc), so all are "quick" (the labels'
# meaning: port/tests/test_labels.cmake; commands: docs/build-source-port.md, "Running the tests"),
# except the deep rollback model searches, which carry their own label "formal" and run on demand.
function(mu_label_quick)
  get_property(tests DIRECTORY PROPERTY TESTS)
  foreach(test IN LISTS tests)
    get_property(labels TEST ${test} PROPERTY LABELS)
    if(NOT labels)
      set_property(TEST ${test} PROPERTY LABELS quick)
    endif()
  endforeach()
endfunction()
cmake_language(DEFER CALL mu_label_quick)

if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_VERSION VERSION_LESS 14)
  message(FATAL_ERROR "melee_game needs GCC 14 or newer: scalar_storage_order, and -ffp-contract=on meaning what the standard says")
endif()
if(MU_NATIVE_MAC_ARM64)
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    message(FATAL_ERROR "The macOS game requires an AArch64 ELF toolchain")
  endif()
  set(MU_GAME_IMAGE_BASE 0x7082800000)
  set(MU_GAME_IMAGE_LIMIT 0x7084000000)
  set(MU_GAME_MACHINE_ARGS --elf-machine 183)
  set(MU_ELF_PAGE_FLAGS -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384)
else()
  set(MU_GAME_IMAGE_BASE 0x82800000)
  set(MU_GAME_IMAGE_LIMIT 0x84000000)
endif()
if(NOT MU_NATIVE_MAC_ARM64 AND
    (NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"))
  message(FATAL_ERROR "melee_game requires an x86-64 target")
endif()
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "melee_game supports Windows x64 and native Linux x86-64")
endif()

get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
# Assertions and the debug file name their source file. Without this they carry the full path of
# the folder the game was built in, which then shows up in every player's crash report.
add_compile_options("-ffile-prefix-map=${REPO}=.")
get_filename_component(MU_TOOLCHAIN_ROOT "${CMAKE_C_COMPILER}" DIRECTORY)
get_filename_component(MU_TOOLCHAIN_ROOT "${MU_TOOLCHAIN_ROOT}/.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${MU_TOOLCHAIN_ROOT}=toolchain")
set(MELEE_DECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../extern/melee" CACHE PATH "checkout of the game sources")
set(D "${MELEE_DECOMP_DIR}")
# Game sources kept outside the tree get the same short name they have inside it, so no build folder
# path reaches the game's assertions or a player's crash report.
get_filename_component(MU_DECOMP_REAL "${D}" ABSOLUTE)
add_compile_options("-ffile-prefix-map=${MU_DECOMP_REAL}=./sourceport/extern/melee")
if(NOT EXISTS "${D}/src/melee/gm/gmmain.c")
  message(FATAL_ERROR "melee_game: no game sources at ${D}")
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
# Require the pinned sources with the native patch applied.
if(EXISTS "${D}/.git" AND EXISTS "${REPO}/tools/prepare_native_sources.py")
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/prepare_native_sources.py" --check --decomp "${D}"
    RESULT_VARIABLE mu_prepared OUTPUT_VARIABLE mu_prepared_out ERROR_VARIABLE mu_prepared_err
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
  if(NOT mu_prepared EQUAL 0)
    message(FATAL_ERROR "melee_game: ${mu_prepared_err}${mu_prepared_out}")
  endif()
  message(STATUS "${mu_prepared_out}")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # LP64 must never widen the console's explicit long fields or its audio sample
  # buffers. Keep the original source/Windows build intact; compile a lexical
  # overlay that preserves 64-bit integers and host ABI shim declarations.
  file(GLOB_RECURSE MU_CONSOLE_INPUTS CONFIGURE_DEPENDS
    "${D}/src/*" "${D}/libs/dolphin/*")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MU_CONSOLE_INPUTS}
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/console_long_overlay.py")
  set(MU_CONSOLE_OVERLAY "${CMAKE_CURRENT_BINARY_DIR}/console-lp64")
  execute_process(COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/console_long_overlay.py" "${D}" "${MU_CONSOLE_OVERLAY}"
    COMMAND_ERROR_IS_FATAL ANY)
  set(D "${MU_CONSOLE_OVERLAY}")
endif()
set(SDK "${D}/libs/dolphin/src/dolphin")
# ---- how game code is compiled: one definition, shared by the game and by the parity library ----
add_library(game_flags INTERFACE)
target_include_directories(game_flags INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include" "${D}/src" "${D}/src/MSL" "${D}/libs/dolphin/include" "${SDK}"
  "${CMAKE_CURRENT_SOURCE_DIR}/include_stub" "${REPO}/port/runtime/abi")
target_compile_definitions(game_flags INTERFACE MU_NATIVE VERSION_GALE01 BUILD_VERSION=0)
if(MU_NATIVE_MAC_ARM64)
  target_compile_definitions(game_flags INTERFACE MU_NATIVE_MAC_ARM64)
  target_compile_options(game_flags INTERFACE -ffixed-x18 -fsigned-char -fno-stack-protector)
else()
  # The console packs u8 and u16 bitfields into one run.
  target_compile_options(game_flags INTERFACE -mno-ms-bitfields)
endif()
# The player release (the host's option of the same name, docs/client-release.md): the Direct
# exception of the Online menu and the online self-test are left out, and the library exports
# mu_public_build so --print-info can tell the packager.
option(NUCLEUS_PUBLIC_BUILD "Build the player release: test hooks left out" OFF)
if(NUCLEUS_PUBLIC_BUILD)
  target_compile_definitions(game_flags INTERFACE NUCLEUS_PUBLIC_BUILD=1)
endif()
# -DMELEE_CCACHE=ON: compile through ccache (agent worktrees; never a release). The compile folder
# stays out of the hash: the -ffile-prefix-map options above leave no build path in the objects.
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/ccache.cmake")
melee_ccache(HASH_DIR OFF)
# GCC 14's scalar replacement loses scalar_storage_order on nested DISC_PTR unions
# (native_disc_layout returns byte-swapped pointers with -O2), on Windows and Linux alike.
# Preserve the actual loads/stores until that optimizer regression is resolved upstream.
target_compile_options(game_flags INTERFACE -fno-tree-sra)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_options(game_flags INTERFACE -fPIC -fvisibility=hidden)
  add_executable(mu_linux_sdk_layout_test tests/linux_sdk_layout.c)
  target_link_libraries(mu_linux_sdk_layout_test PRIVATE game_flags)
  set_target_properties(mu_linux_sdk_layout_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  add_test(NAME native_linux_sdk_layout COMMAND mu_linux_sdk_layout_test)
  add_test(NAME native_console_long_overlay COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/test_console_long_overlay.py")
  add_test(NAME native_game_image_bounds COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/test_check_game_image.py")
  add_test(NAME native_audio_map_ranges COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/test_audio_ranges.py")
endif()
option(MELEE_DEV_FAST "Use GCC's faster developer optimization and line-table debug info" OFF)
set(MU_GAME_OPTIMIZATION -O2 -g)
if(MELEE_DEV_FAST AND NOT NUCLEUS_PUBLIC_BUILD)
  # Some standalone fixtures rely on O2 to remove unused production paths before link.
  set(MU_GAME_OPTIMIZATION "$<IF:$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>,-O2;-g,-O1;-g1;-pipe>")
endif()
target_compile_options(game_flags INTERFACE
  "${MU_GAME_OPTIMIZATION}"
  -include "${CMAKE_CURRENT_SOURCE_DIR}/include/mu_native.h"   # only C targets link game_flags
  -fno-strict-aliasing       # the sources read floats through integer pointers throughout
  -fwrapv
  -fno-aggressive-loop-optimizations   # the sources read one entry past a table on a loop's last pass; GCC took that as proof the pass never runs and dropped it (Peach's third down special item)
  -fno-builtin               # no folding sin() at compile time or sqrt() into an instruction: the game's own maths decides
  -ffp-contract=on           # fuse a*b+c only inside one expression, as the console compiler did
  -fexec-charset=CP932       # the game's string literals are Shift-JIS at run time
  -w)
# M0 evidence build only: counts non-finite inputs to the maths routines (include/mu_math_audit.h).
option(MU_MATH_AUDIT "Count non-finite inputs to audited maths routines" OFF)
if(MU_MATH_AUDIT)
  target_compile_definitions(game_flags INTERFACE MU_MATH_AUDIT)
endif()
set(MELEE_CPU_BASELINE "AVX2" CACHE STRING "Instruction set baseline, matching the host: AVX2, AVX or SSE2")
if(NOT MU_NATIVE_MAC_ARM64 AND MELEE_CPU_BASELINE STREQUAL "AVX2")
  target_compile_options(game_flags INTERFACE -mavx2 -mfma)
elseif(NOT MU_NATIVE_MAC_ARM64 AND MELEE_CPU_BASELINE STREQUAL "AVX")
  target_compile_options(game_flags INTERFACE -mavx)
endif()
# Disc pointers are 32-bit slots holding real addresses, so everything the game can point at has to
# sit below 4 GB: the image at a fixed base with relocation off, MEM1 placed by the host.
if(WIN32)
  set(LOW_IMAGE_LINK_OPTIONS -static-libgcc -static-libstdc++ -Wl,--disable-dynamicbase -Wl,--disable-high-entropy-va)
  set(LOW_TEST_LINK_OPTIONS ${LOW_IMAGE_LINK_OPTIONS} -Wl,--image-base,0x90000000)
else()
  # A low non-PIE executable is sufficient for pointer-slot unit tests. The game
  # itself remains an ELF shared object at its console-compatible preferred base.
  set(LOW_IMAGE_LINK_OPTIONS -Wl,-Bsymbolic -Wl,-z,defs)
  set(LOW_TEST_LINK_OPTIONS -no-pie -Wl,-Ttext-segment=0x40000000)
endif()

add_executable(mu_disc_layout_test EXCLUDE_FROM_ALL tests/disc_layout.c shim/mu_disc_layout.c)
set_target_properties(mu_disc_layout_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_disc_layout_test PRIVATE game_flags)
add_test(NAME native_disc_layout COMMAND mu_disc_layout_test)

add_executable(mu_command_test EXCLUDE_FROM_ALL tests/command.c "${D}/src/melee/lb/lbcommand.c"
                                                "${D}/src/melee/lb/lb_013B.c")
set_target_properties(mu_command_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_command_test PRIVATE game_flags)
target_link_options(mu_command_test PRIVATE ${LOW_TEST_LINK_OPTIONS})
add_test(NAME native_command_loop COMMAND mu_command_test)

add_executable(mu_match_test EXCLUDE_FROM_ALL tests/match_override.c shim/mu_match.c)
set_target_properties(mu_match_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_match_test PRIVATE game_flags)
target_include_directories(mu_match_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include" "${REPO}/port/runtime/abi")
add_test(NAME native_match_override COMMAND mu_match_test)

# Opponents' skins' records end with their scene (Fighter_800679B0), not only when a fighter unloads.
add_executable(mu_port_costume_records_test EXCLUDE_FROM_ALL tests/port_costume_records.c shim/mu_port_costume.c)
set_target_properties(mu_port_costume_records_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_port_costume_records_test PRIVATE game_flags)
target_include_directories(mu_port_costume_records_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
add_test(NAME native_port_costume_records COMMAND mu_port_costume_records_test)

# Run the exact production major runner with scene stubs, plus the content hook's real cache calls.
set(CONTENT_MAJOR_RUNNER "${CMAKE_CURRENT_BINARY_DIR}/content_major_runner.h")
if(MELEE_PYTHON)
  set(CONTENT_TEST_PYTHON "${MELEE_PYTHON}")
else()
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  set(CONTENT_TEST_PYTHON "${Python3_EXECUTABLE}")
endif()
add_custom_command(OUTPUT "${CONTENT_MAJOR_RUNNER}"
  COMMAND "${CONTENT_TEST_PYTHON}" "${REPO}/tools/native_major_fixture.py"
    "${D}/src/melee/gm/gm_1A3F.c" "${CONTENT_MAJOR_RUNNER}"
  DEPENDS "${REPO}/tools/native_major_fixture.py" "${D}/src/melee/gm/gm_1A3F.c"
  VERBATIM)
add_executable(mu_content_transition_test EXCLUDE_FROM_ALL
  tests/content_transition.c shim/mu_content.c "${CONTENT_MAJOR_RUNNER}")
set_target_properties(mu_content_transition_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_content_transition_test PRIVATE game_flags)
target_include_directories(mu_content_transition_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME native_content_transition COMMAND mu_content_transition_test)

set(CREDITS_PARTICLE_FUNCTION "${CMAKE_CURRENT_BINARY_DIR}/credits_particle_function.h")
add_custom_command(OUTPUT "${CREDITS_PARTICLE_FUNCTION}"
  COMMAND "${CONTENT_TEST_PYTHON}" "${REPO}/tools/native_major_fixture.py"
    "${D}/src/melee/gm/gmstaffroll.c" "${CREDITS_PARTICLE_FUNCTION}" --function gm_801AB200_ptcl
  DEPENDS "${REPO}/tools/native_major_fixture.py" "${D}/src/melee/gm/gmstaffroll.c"
  VERBATIM)
foreach(credits_variant native console)
  add_executable(mu_credits_${credits_variant}_test EXCLUDE_FROM_ALL
    tests/credits_particle.c "${CREDITS_PARTICLE_FUNCTION}")
  set_target_properties(mu_credits_${credits_variant}_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  target_include_directories(mu_credits_${credits_variant}_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  if(credits_variant STREQUAL "native")
    target_compile_definitions(mu_credits_${credits_variant}_test PRIVATE MU_NATIVE)
  endif()
  add_test(NAME credits_particle_${credits_variant} COMMAND mu_credits_${credits_variant}_test)
endforeach()

add_executable(mu_record_start_test tests/record_start.c)
set_target_properties(mu_record_start_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_record_start_test PRIVATE game_flags)
target_compile_options(mu_record_start_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_record_start_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_record_start COMMAND mu_record_start_test)

add_executable(mu_rollback_load_test EXCLUDE_FROM_ALL tests/rollback_load.c)
set_target_properties(mu_rollback_load_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_rollback_load_test PRIVATE game_flags)
target_compile_options(mu_rollback_load_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_rollback_load_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_rollback_load COMMAND mu_rollback_load_test)
add_test(NAME rollback_recaptures_next_predicted_body COMMAND mu_rollback_load_test load-tags)
add_test(NAME rollback_recaptures_loaded_body_when_still_predicted COMMAND mu_rollback_load_test recapture-loaded)
add_test(NAME online_match_exit_releases_game_rules COMMAND mu_rollback_load_test match-exit)
add_test(NAME rollback_confirmed_history_keeps_the_seat COMMAND mu_rollback_load_test history-seat)
add_test(NAME online_pad_loop_obeys_host_results COMMAND mu_rollback_load_test pad-loop)
add_test(NAME online_advance_waits_for_rollback COMMAND mu_rollback_load_test advance-rollback)
add_test(NAME online_disconnect_survives_rollback COMMAND mu_rollback_load_test disconnect-rollback)
add_test(NAME rollback_prediction_input_boundaries COMMAND mu_rollback_load_test predictor-boundaries)
add_test(NAME rollback_correction_boundaries COMMAND mu_rollback_load_test correction-boundaries)
add_test(NAME online_frame_boundaries COMMAND mu_rollback_load_test frame-boundaries)

# The rollback model check (docs/formal-rollback.md): every schedule of two to four peers inside
# small bounds, on the production code. The game half is shim/mu_online.c inside the decomp's scene
# loop around a toy game; the host half is the Slippi layer's per-frame input flow or the direct
# session's. All of it is cut out of the production files unchanged by
# tools/formal/extract_rollback_host.py (a renamed or removed function fails this build).
set(ROLLBACK_MODEL_DIR "${CMAKE_CURRENT_BINARY_DIR}/rollback_model")
set(ROLLBACK_MODEL_HOST "${ROLLBACK_MODEL_DIR}/rollback_net.inc" "${ROLLBACK_MODEL_DIR}/rollback_online.inc"
  "${ROLLBACK_MODEL_DIR}/rollback_p2p.inc" "${ROLLBACK_MODEL_DIR}/rollback_p2p_constants.inc")
set(ROLLBACK_MODEL_SCENE "${ROLLBACK_MODEL_DIR}/rollback_scene.inc")
add_custom_command(OUTPUT ${ROLLBACK_MODEL_HOST} ${ROLLBACK_MODEL_SCENE}
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${ROLLBACK_MODEL_DIR}"
  COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/formal/extract_rollback_host.py" "${ROLLBACK_MODEL_DIR}" "${MELEE_DECOMP_DIR}"
  DEPENDS "${REPO}/tools/formal/extract_rollback_host.py"
    "${REPO}/port/runtime/hle/slippi_net.cpp" "${REPO}/port/runtime/hle/slippi_online.cpp"
    "${REPO}/port/runtime/mu_net/rollback_session.cpp" "${MELEE_DECOMP_DIR}/src/melee/lb/lb_0195.c"
    "${MELEE_DECOMP_DIR}/src/melee/gm/gmscene.c" "${MELEE_DECOMP_DIR}/src/sysdolphin/baselib/controller.c"
  VERBATIM)
add_library(mu_rollback_model_game OBJECT EXCLUDE_FROM_ALL tests/formal/rollback_model_game.c ${ROLLBACK_MODEL_SCENE})
set_target_properties(mu_rollback_model_game PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_rollback_model_game PRIVATE game_flags)
target_include_directories(mu_rollback_model_game PRIVATE "${ROLLBACK_MODEL_DIR}")
target_compile_options(mu_rollback_model_game PRIVATE -O2 -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
add_executable(mu_rollback_model_test EXCLUDE_FROM_ALL tests/formal/rollback_model.cpp
  "${REPO}/port/runtime/mu_net/input_transport.cpp" "${REPO}/port/third_party/monocypher/monocypher.c"
  $<TARGET_OBJECTS:mu_rollback_model_game> ${ROLLBACK_MODEL_HOST})
set_target_properties(mu_rollback_model_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_include_directories(mu_rollback_model_test PRIVATE "${ROLLBACK_MODEL_DIR}" tests/formal
  "${REPO}/port/runtime/hle" "${REPO}/port/runtime/host" "${REPO}/port/runtime/abi" "${REPO}/port/runtime/mu_net"
  "${REPO}/port/third_party" "${REPO}/port/third_party/monocypher")
target_compile_options(mu_rollback_model_test PRIVATE -O2)
target_compile_definitions(mu_rollback_model_test PRIVATE NOMINMAX)
target_link_options(mu_rollback_model_test PRIVATE -Wl,--gc-sections)
if(WIN32)
  target_link_options(mu_rollback_model_test PRIVATE -static)
endif()
# Each test is one complete search (every schedule inside its bounds) or one kept schedule.
# mu_rollback_model: quick tier. mu_rollback_deep: the same checker on wider bounds, label "formal",
# run on demand (python tools/run_tests.py formal). docs/formal-rollback.md lists what each covers.
function(mu_rollback_model name)
  add_test(NAME rollback_model_${name} COMMAND mu_rollback_model_test ${ARGN})
  set_tests_properties(rollback_model_${name} PROPERTIES TIMEOUT 120)
endfunction()
function(mu_rollback_deep name)
  add_test(NAME rollback_deep_${name} COMMAND mu_rollback_model_test ${ARGN})
  # Two at a time under ctest -j8: a deep search holds up to about 1 GB of states.
  set_tests_properties(rollback_deep_${name} PROPERTIES TIMEOUT 3600 LABELS formal PROCESSORS 4)
endfunction()
set(RM_SMALL --presses 1 --acks 0 --capacity 1)
set(RM_LAG --prefix "3A b 4A")            # A seven frames ahead, with a button pressed on the way
set(RM_BURST --prefix "8A b 8B <")        # both waiting for the other, then one burst arrives
# The two hosts side by side on every schedule: every rule on each, and at every step the same pace,
# pads, match state, final frames and guesses (--strict). --states pins the number of distinct
# states, which changes with any change of behavior inside the bounds.
set(RM_BOTH --host both --strict)
mu_rollback_model(hosts_agree_in_step ${RM_BOTH} --frames 4 ${RM_SMALL} --states 24512)
mu_rollback_model(hosts_agree_one_peer_ahead ${RM_BOTH} --frames 3 ${RM_SMALL} ${RM_LAG} --states 29971)
mu_rollback_model(hosts_agree_after_a_burst ${RM_BOTH} --frames 2 ${RM_SMALL} ${RM_BURST} --dups 1 --drops 1)
mu_rollback_model(hosts_agree_from_frame_one ${RM_BOTH} --frames 3 ${RM_SMALL} --base 1)
mu_rollback_model(hosts_agree_at_match_start ${RM_BOTH} --frames 4 ${RM_SMALL} --base 3)
mu_rollback_model(hosts_agree_on_first_predicted_frames ${RM_BOTH} --frames 4 ${RM_SMALL} --base 74)
mu_rollback_model(hosts_agree_on_a_pad_timer_hitch ${RM_BOTH} --frames 3 ${RM_SMALL} --hitches 1)
mu_rollback_model(hosts_agree_on_a_hitch_after_a_stall ${RM_BOTH} --frames 2 ${RM_SMALL} --prefix "8A 8B <" --hitches 1)
mu_rollback_model(hosts_agree_on_a_clock_gap ${RM_BOTH} --frames 2 ${RM_SMALL} --base 149 --syncs 1)
mu_rollback_model(hosts_agree_on_a_clock_gap_in_the_opening ${RM_BOTH} --frames 3 ${RM_SMALL} --base 88 --syncs 1)
mu_rollback_model(hosts_agree_on_a_clock_gap_while_stalled ${RM_BOTH} --frames 3 ${RM_SMALL} --base 149 --prefix "8A" --syncs 1)
mu_rollback_model(hosts_agree_on_a_lost_connection ${RM_BOTH} --frames 2 ${RM_SMALL} --prefix "5A" --disconnects 1)
mu_rollback_model(hosts_agree_on_the_seven_second_rule ${RM_BOTH} --frames 2 ${RM_SMALL} --stall-clock --prefix "8A 418A")
mu_rollback_model(hosts_agree_on_thirty_seconds_for_a_first_frame ${RM_BOTH} --frames 1 ${RM_SMALL} --base 1 --stall-clock --prefix "1797A")
mu_rollback_model(hosts_notice_a_state_fault ${RM_BOTH} --frames 2 ${RM_SMALL} --corrupts 1)
# One host alone: more in flight, other input delays.
mu_rollback_model(slippi_late_packets_and_acks --frames 3 --presses 1 --acks 1 --capacity 2 --states 49249)
mu_rollback_model(direct_late_packets_and_acks --host direct --frames 3 --presses 1 --acks 1 --capacity 2 --states 26147)
mu_rollback_model(slippi_delay_one --frames 3 ${RM_SMALL} --delay 1 ${RM_LAG})
mu_rollback_model(slippi_delay_four --frames 3 ${RM_SMALL} --delay 4 --prefix "3B a 5B 2A")
# Three and four players (the Slippi layer; the direct session plays two).
mu_rollback_model(three_players_one_ahead --players 3 --frames 1 ${RM_SMALL} --prefix "3A 4A")
mu_rollback_model(three_players_two_ahead --players 3 --frames 1 --presses 0 --acks 0 --capacity 1 --prefix "2A 2B a b 3A 3B")
mu_rollback_model(four_players_every_arrival_order --players 4 --frames 0 --presses 0 --acks 0 --capacity 1 --prefix "2A a 2A b B c C")
# A difference between the hosts that is not fixed yet (docs/formal-rollback.md, "Findings"): the run
# states what should hold and must fail today with the given words. None is open.
function(mu_rollback_finding name words)
  mu_rollback_model(finding_${name} ${ARGN} --expect "${words}")
endfunction()
# The checker has teeth: a planted fault must be reported (a changed pad in a delivered packet, a
# snapshot pool one slot short).
mu_rollback_model(notices_a_changed_pad ${RM_BOTH} --frames 4 ${RM_SMALL} --plant 1 --expect "who sent")
mu_rollback_model(notices_a_missing_snapshot_slot --frames 3 ${RM_SMALL} ${RM_LAG} --plant 2 --expect "no snapshot")
# Deep searches, on demand.
set(RM_WIDE --presses 2 --acks 0 --capacity 1)
mu_rollback_deep(hosts_agree_in_step_five_frames ${RM_BOTH} --frames 5 ${RM_WIDE})
mu_rollback_deep(hosts_agree_lag_four_frames ${RM_BOTH} --frames 4 ${RM_WIDE} ${RM_LAG})
mu_rollback_deep(hosts_agree_late_packets_and_acks ${RM_BOTH} --frames 3 --presses 1 --acks 1 --capacity 2)
mu_rollback_deep(hosts_agree_delay_one ${RM_BOTH} --frames 3 ${RM_SMALL} --delay 1 ${RM_LAG})
mu_rollback_deep(hosts_agree_delay_four ${RM_BOTH} --frames 3 ${RM_SMALL} --delay 4 --prefix "3B a 5B 2A")
mu_rollback_deep(hosts_notice_a_state_fault_three_frames ${RM_BOTH} --frames 3 ${RM_SMALL} --corrupts 1)
foreach(host slippi direct)
  mu_rollback_deep(${host}_in_step_six_frames --host ${host} --frames 6 ${RM_SMALL})
  mu_rollback_deep(${host}_three_packets_two_acks --host ${host} --frames 4 --presses 1 --acks 2 --capacity 3)
  mu_rollback_deep(${host}_two_losses_two_duplicates --host ${host} --frames 2 --presses 1 --acks 1 --capacity 2 ${RM_BURST} --dups 2 --drops 2)
  mu_rollback_deep(${host}_match_start_from_frame_one --host ${host} --frames 9 ${RM_SMALL} --base 1)
  mu_rollback_deep(${host}_two_clock_gaps_and_a_hitch --host ${host} --frames 3 ${RM_SMALL} --base 88 --syncs 2 --hitches 1)
  mu_rollback_deep(${host}_fault_and_lost_connection --host ${host} --frames 3 ${RM_SMALL} ${RM_LAG} --corrupts 1 --disconnects 1)
  mu_rollback_deep(${host}_seven_second_rule_both_running --host ${host} --frames 2 --presses 1 --acks 1 --capacity 2 --stall-clock --prefix "8A 416A")
endforeach()
mu_rollback_deep(three_players_in_step --players 3 --frames 2 ${RM_SMALL})
add_executable(mu_setjmp_test EXCLUDE_FROM_ALL tests/setjmp.c shim/mu_setjmp.c)
set_target_properties(mu_setjmp_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_setjmp_test PRIVATE game_flags)
add_test(NAME native_setjmp COMMAND mu_setjmp_test)

add_executable(mu_alarm_test EXCLUDE_FROM_ALL tests/alarm.c shim/mu_os.c)
set_target_properties(mu_alarm_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_alarm_test PRIVATE game_flags)
add_test(NAME native_alarm COMMAND mu_alarm_test)

add_executable(mu_preload_compaction_test EXCLUDE_FROM_ALL
  tests/preload_compaction.c "${D}/src/sysdolphin/baselib/archive.c")
set_target_properties(mu_preload_compaction_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_preload_compaction_test PRIVATE game_flags)
target_compile_options(mu_preload_compaction_test PRIVATE
  -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_preload_compaction_test PRIVATE ${LOW_TEST_LINK_OPTIONS} -Wl,--gc-sections)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(mu_preload_compaction_test PRIVATE -Wl,--section-start=.test_arena=0x90000000)
endif()
add_test(NAME native_preload_compaction COMMAND mu_preload_compaction_test)

# Exercise the actual private sound-bank bookkeeping without disc/renderer dependencies, and the
# shim's disc read of a bank (shim/mu_dvd.c) against a disc image of the test's own.
add_executable(mu_synth_bank_test EXCLUDE_FROM_ALL tests/synth_bank.c tests/synth_bank_disc.c shim/mu_dvd.c)
set_target_properties(mu_synth_bank_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_synth_bank_test PRIVATE game_flags)
target_compile_options(mu_synth_bank_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_synth_bank_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_synth_bank COMMAND mu_synth_bank_test)

# Exercise the production AX voice service path when full and partial address
# updates are coalesced before the DSP copy runs.
add_executable(mu_ax_addr_sync_test tests/ax_addr_sync.c)
set_target_properties(mu_ax_addr_sync_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_ax_addr_sync_test PRIVATE game_flags)
target_compile_options(mu_ax_addr_sync_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_ax_addr_sync_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_ax_addr_sync COMMAND mu_ax_addr_sync_test)

add_executable(mu_ax_commands_test tests/ax_commands.c shim/mu_online_audio.c)
set_target_properties(mu_ax_commands_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_ax_commands_test PRIVATE game_flags)
target_compile_options(mu_ax_commands_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_ax_commands_test PRIVATE ${LOW_TEST_LINK_OPTIONS} -Wl,--gc-sections)
add_test(NAME native_ax_commands COMMAND mu_ax_commands_test)

add_executable(mu_synth_ratio_test tests/synth_ratio.c)
set_target_properties(mu_synth_ratio_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_synth_ratio_test PRIVATE game_flags)
target_compile_options(mu_synth_ratio_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_synth_ratio_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_synth_ratio COMMAND mu_synth_ratio_test)
# Wobbuffet's decaying counter damage converts below zero as the console does (B-281).
add_executable(mu_sonans_damage_test EXCLUDE_FROM_ALL tests/sonans_damage.c tests/sonans_damage_stubs.c)
set_target_properties(mu_sonans_damage_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_sonans_damage_test PRIVATE game_flags)
target_compile_options(mu_sonans_damage_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_sonans_damage_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_sonans_damage COMMAND mu_sonans_damage_test)

# Verify field-aware card payload byte-order conversion for save and name-tag data.
add_executable(mu_card_endian_test tests/card_endian.c "${D}/src/melee/lb/lbcardserial.c")
set_target_properties(mu_card_endian_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_card_endian_test PRIVATE game_flags)
add_test(NAME native_card_endian COMMAND mu_card_endian_test)

# Every annotated DISC_STRUCT field sits at its console offset in the host layout (tools/disc_offset_audit.py).
# An 8-byte pointer field in a disc struct shifted Link's attributes from +0x94 and went unnoticed.
# Layout compilation runs on header/configuration changes. CTest still checks
# every recorded discrepancy, including in a merge run with result reuse off.
set(MU_DISC_AUDIT "${REPO}/tools/disc_offset_audit.py")
file(GLOB_RECURSE MU_DISC_AUDIT_HEADERS CONFIGURE_DEPENDS
  "${D}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include_stub/*.h" "${REPO}/port/runtime/abi/*.h")
set(MU_DISC_AUDIT_RESULT "${CMAKE_CURRENT_BINARY_DIR}/native-disc-offsets.json")
add_custom_command(OUTPUT "${MU_DISC_AUDIT_RESULT}"
  COMMAND "${CONTENT_TEST_PYTHON}" "${MU_DISC_AUDIT}"
    --build "${CMAKE_CURRENT_BINARY_DIR}" --decomp "${D}" --ninja "${CMAKE_MAKE_PROGRAM}"
    --prepare "${MU_DISC_AUDIT_RESULT}"
  DEPENDS "${MU_DISC_AUDIT}" ${MU_DISC_AUDIT_HEADERS} "${CMAKE_C_COMPILER}"
    "${CMAKE_CURRENT_BINARY_DIR}/build.ninja" "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/rules.ninja"
  VERBATIM)
add_custom_target(mu_disc_offset_probes DEPENDS "${MU_DISC_AUDIT_RESULT}")
add_test(NAME native_disc_offsets COMMAND "${CONTENT_TEST_PYTHON}" "${MU_DISC_AUDIT}"
  --result "${MU_DISC_AUDIT_RESULT}")

# ---- source implementations of assembly-only SDK maths ----
# Native game builds never consume generated PPC translations or a retail DOL.
add_library(sdk_math OBJECT math/sdk_math.c math/estimates.c)
target_link_libraries(sdk_math PRIVATE game_flags)
target_compile_options(sdk_math PRIVATE -ffp-contract=off)
set_target_properties(sdk_math PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)

# ---- what is compiled ----
file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS "${D}/src/melee/*.c" "${D}/src/sysdolphin/*.c")
# Define the CPU's hitlag decision in a private input, preserving the user's decomp checkout.
set(MU_CPU_SOURCE "${D}/src/melee/ft/kinds/ftCommon/ftCo_0A01.c")
set(MU_CPU_FIXED "${CMAKE_CURRENT_BINARY_DIR}/native-cpu/ftCo_0A01.c")
add_custom_command(OUTPUT "${MU_CPU_FIXED}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_cpu_overlay.py"
    "${MU_CPU_SOURCE}" "${MU_CPU_FIXED}"
  DEPENDS "${MU_CPU_SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_cpu_overlay.py"
  VERBATIM)
list(REMOVE_ITEM GAME_SOURCES "${MU_CPU_SOURCE}")
list(APPEND GAME_SOURCES "${MU_CPU_FIXED}")
set_source_files_properties("${MU_CPU_FIXED}" PROPERTIES
  INCLUDE_DIRECTORIES "${D}/src/melee/ft/kinds/ftCommon")
# card.c builds each card command in a stack local, sets only the fields its type uses and copies the
# whole struct into its ring (fn_803AC168). Zeroed locals keep the unset union bytes and padding free of
# stack bytes, so two processes at the same frame hold the same ring (Friends join-in-progress).
set_source_files_properties("${D}/src/sysdolphin/baselib/card.c" PROPERTIES
  COMPILE_OPTIONS "-ftrivial-auto-var-init=zero")
set(MU_CPU_HITLAG_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/native_cpu_hitlag_branch.h")
add_custom_command(OUTPUT "${MU_CPU_HITLAG_FIXTURE}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_cpu_overlay.py"
    "${MU_CPU_SOURCE}" "${MU_CPU_HITLAG_FIXTURE}" --hitlag-fixture
  DEPENDS "${MU_CPU_SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_cpu_overlay.py"
  VERBATIM)
add_executable(mu_cpu_hitlag_test EXCLUDE_FROM_ALL tests/cpu_hitlag.c "${MU_CPU_HITLAG_FIXTURE}")
set_target_properties(mu_cpu_hitlag_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_include_directories(mu_cpu_hitlag_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_test(NAME native_cpu_hitlag COMMAND mu_cpu_hitlag_test)
# The console's C library is kept only where its results reach the simulation: the maths, and rand.
set(LIBC_SOURCES "${D}/src/MSL/math.c" "${D}/src/MSL/math_1.c" "${D}/src/MSL/math_data.c" "${D}/src/MSL/trigf.c" "${D}/src/MSL/float.c" "${D}/src/MSL/rand.c")
# The halves of the SDK that sit above the hardware. What sat below it is the host's job.
file(GLOB SDK_SOURCES CONFIGURE_DEPENDS "${SDK}/gx/*.c" "${SDK}/ax/*.c" "${SDK}/axfx/*.c" "${SDK}/mtx/*.c"
  "${SDK}/thp/*.c")   # THP is a video decoder: computation, no hardware. MCC/FIO: see shim/mu_devkit.c
list(APPEND SDK_SOURCES "${SDK}/os/OSAlloc.c" "${SDK}/os/OSArena.c" "${SDK}/pad/PadClamp.c")
# Written for the hardware itself, or in its assembly; the native build has its own versions of these.
list(REMOVE_ITEM SDK_SOURCES "${SDK}/gx/GXFifo.c" "${SDK}/mtx/psmtx.c")
file(GLOB_RECURSE SHIM_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shim/*.c")
option(MU_MENU_ARCHIVES "Build the installed menu archive category" ON)
option(MU_NEW_STAGES "Build the installed stage category and stage-select pages" ON)
option(MU_STAGE_SKINS "Build the installed stage skin category" ON)
if(MU_STAGE_SKINS)
  list(APPEND SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/mods/mu_stage_skin_compat.c")
else()
  list(REMOVE_ITEM SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_mods_category_stages.c")
  set_property(SOURCE shim/mu_mods_categories.c APPEND PROPERTY COMPILE_DEFINITIONS MU_STAGE_SKINS_DISABLED)
endif()
set(MU_NEW_STAGE_GAME_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/mods/mu_new_stages.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/mods/mu_mods_category_new_stages.c")
if(MU_NEW_STAGES)
  list(APPEND SHIM_SOURCES ${MU_NEW_STAGE_GAME_SOURCES})
endif()
set_property(SOURCE shim/mu_mods_categories.c shim/mu_stage_select_extension.c shim/mu_entry.c
  APPEND PROPERTY COMPILE_DEFINITIONS "MU_NEW_STAGES=$<BOOL:${MU_NEW_STAGES}>")
set(MU_CATEGORY_ADAPTER "${CMAKE_CURRENT_SOURCE_DIR}/mods/mu_mods_category_menus.c")
if(MU_MENU_ARCHIVES)
  list(APPEND SHIM_SOURCES "${MU_CATEGORY_ADAPTER}")
endif()
file(GLOB MU_GALLERY_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_mods*.c")
set_property(SOURCE ${MU_GALLERY_SOURCES} "${MU_CATEGORY_ADAPTER}" "${D}/src/melee/mn/mnmain.c"
  APPEND PROPERTY COMPILE_DEFINITIONS "MU_MODS_EXTRA_CATEGORY=$<BOOL:${MU_MENU_ARCHIVES}>")
# Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
# CSS accesses mncharsel's private state through one include, never a second TU.
list(REMOVE_ITEM SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_squad_css.c")
target_compile_definitions(game_flags INTERFACE MU_SQUAD=1)
# Replacements for SDK files written against the hardware itself (see the REMOVE_ITEM above).
file(GLOB GXNATIVE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gxnative/*.c")
list(APPEND SHIM_SOURCES ${GXNATIVE_SOURCES})
# The SDK's AXOut.c with the Faster sound effects switch (axnative/AXOut.c).
list(REMOVE_ITEM SDK_SOURCES "${SDK}/ax/AXOut.c")
list(APPEND SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/axnative/AXOut.c")
# Native fighter code is loaded from .mufighter files. Installed data-only fighters use retail code.
# Fighter plugin sources live outside this repo (fighter-plugins); set
# MEXFT_FIGHTERS_DIR to a checkout to build plugins alongside the game library.
target_compile_definitions(game_flags INTERFACE MU_FIGHTER_PLUGINS=1)
file(GLOB MEXFT_COMMON CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mexft/common/*.c")
list(APPEND SHIM_SOURCES ${MEXFT_COMMON}
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_roster.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_plugins.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_runtime.c")
add_executable(mu_fighter_kind_test EXCLUDE_FROM_ALL tests/fighter_kind.c)
set_target_properties(mu_fighter_kind_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_fighter_kind_test PRIVATE game_flags)
target_compile_options(mu_fighter_kind_test PRIVATE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables)
target_link_options(mu_fighter_kind_test PRIVATE -Wl,--gc-sections)
add_test(NAME native_fighter_kind COMMAND mu_fighter_kind_test)
set(MEXFT_FIGHTERS_DIR "" CACHE PATH
  "External folder of fighter plugin sources (each <fighter>/mexft.txt, e.g. fighter-plugins)")
set(MEXFT_MODULES)
set(MEXFT_PLUGIN_NAMES)
set(MEXFT_MANIFESTS)
if(MEXFT_FIGHTERS_DIR)
  if(NOT IS_DIRECTORY "${MEXFT_FIGHTERS_DIR}")
    message(FATAL_ERROR "MEXFT_FIGHTERS_DIR is not a directory: ${MEXFT_FIGHTERS_DIR}")
  endif()
  file(GLOB MEXFT_MANIFESTS CONFIGURE_DEPENDS "${MEXFT_FIGHTERS_DIR}/*/mexft.txt")
  if(NOT MEXFT_MANIFESTS)
    message(FATAL_ERROR "MEXFT_FIGHTERS_DIR has no */mexft.txt manifests: ${MEXFT_FIGHTERS_DIR}")
  endif()
endif()
if(NOT Python3_EXECUTABLE)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
endif()
add_test(NAME native_no_bundled_fighters COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_bundled_fighters.py" "${CMAKE_CURRENT_SOURCE_DIR}/mexft")
set(MEXFT_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_prepare.py")
# The MexTK headers fighter plugins build against: tmce/MexTK plus newer m-ex member names.
# Always built so melee_game's plugin layout id stays identical with or without MEXFT_FIGHTERS_DIR.
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_overlay.py"
          --tmce "${CMAKE_CURRENT_SOURCE_DIR}/tmce"
          --compat "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/compat_fields.txt"
          --out "${CMAKE_CURRENT_BINARY_DIR}/mexft/overlay"
  RESULT_VARIABLE mexft_rc OUTPUT_VARIABLE mexft_log ERROR_VARIABLE mexft_err
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT mexft_rc EQUAL 0)
  message(FATAL_ERROR "mexft overlay: ${mexft_err}")
endif()
message(STATUS "${mexft_log}")
file(GLOB_RECURSE mexft_overlay_inputs "${CMAKE_CURRENT_SOURCE_DIR}/tmce/MexTK/*.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/tmce/native/*.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${mexft_overlay_inputs}
  "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_overlay.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/compat_fields.txt")
# The id of the layouts fighter code is compiled against (tools/mexft/mexft_abi.py): the game
# has it, each plugin has the one it was built with, and the game loads a plugin with its own.
set(MEXFT_ABI_INPUTS "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mex.h" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_adapter.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mu_ak_fighter.h" "${CMAKE_CURRENT_BINARY_DIR}/mexft/overlay")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_abi.py"
          --out "${CMAKE_CURRENT_BINARY_DIR}/mexft/abi/mexft_abi.h" ${MEXFT_ABI_INPUTS}
  RESULT_VARIABLE mexft_rc OUTPUT_VARIABLE mexft_log ERROR_VARIABLE mexft_err OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT mexft_rc EQUAL 0)
  message(FATAL_ERROR "mexft abi: ${mexft_err}")
endif()
message(STATUS "${mexft_log}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mex.h" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_adapter.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_plugin.h" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mu_ak_fighter.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_abi.py")
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_plugins.c" APPEND PROPERTY
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/mexft/abi")
foreach(mexft_manifest ${MEXFT_MANIFESTS})
  get_filename_component(mexft_dir "${mexft_manifest}" DIRECTORY)
  get_filename_component(mexft_name "${mexft_dir}" NAME)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mexft_manifest}")
  # A glob, so that adding a native.edits file reconfigures too.
  file(GLOB mexft_edits CONFIGURE_DEPENDS "${mexft_dir}/native.edits")
  if(mexft_edits)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${mexft_edits})
  endif()
  # "hold <reason>" in the manifest: code that needs a hand edit first; the fighter stays locked.
  file(STRINGS "${mexft_manifest}" mexft_hold REGEX "^hold ")
  if(mexft_hold)
    message(STATUS "mexft ${mexft_name}: held, stays locked (${mexft_hold})")
    continue()
  endif()
  file(GLOB_RECURSE mexft_sources CONFIGURE_DEPENDS "${mexft_dir}/*.c")
  set(mexft_out "${CMAKE_CURRENT_BINARY_DIR}/mexft/${mexft_name}")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${MEXFT_TOOL}" --manifest "${mexft_manifest}" --name ${mexft_name}
            --out "${mexft_out}" --symbols "${MU_DECOMP_REAL}/config/GALE01/symbols.txt"
            --functions "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/ftFunction.txt"
            --functions "${CMAKE_CURRENT_SOURCE_DIR}/tmce/MexTK/ftFunction.txt"
            --item-functions "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/itFunction.txt"
            --item-functions "${CMAKE_CURRENT_SOURCE_DIR}/tmce/MexTK/itFunction.txt"
            --shim "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mex.h"
            --adapter "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_adapter.h"
            --mextk "${CMAKE_CURRENT_SOURCE_DIR}/tmce/MexTK/include"
            --mex-link "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/m-ex/melee.link"
            --mex-include "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/m-ex/include" ${mexft_sources}
    RESULT_VARIABLE mexft_rc OUTPUT_VARIABLE mexft_log ERROR_VARIABLE mexft_err
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT mexft_rc EQUAL 0)
    message(FATAL_ERROR "mexft/${mexft_name}: ${mexft_err}")
  endif()
  message(STATUS "${mexft_log}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mexft_manifest}" ${mexft_sources}
    "${MEXFT_TOOL}" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_adapter.h" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mex.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/m-ex/melee.link")
  list(APPEND MEXFT_PLUGIN_NAMES ${mexft_name})
  set(MEXFT_PLUGIN_MODULES_${mexft_name})
  # What MxDt calls the fighter: the manifest's "mex-name" line, else its "name".
  file(STRINGS "${mexft_manifest}" mexft_mex_name REGEX "^mex-name ")
  if(NOT mexft_mex_name)
    file(STRINGS "${mexft_manifest}" mexft_mex_name REGEX "^name ")
  endif()
  list(GET mexft_mex_name 0 mexft_mex_name)
  string(REGEX REPLACE "^(mex-)?name +" "" mexft_mex_name "${mexft_mex_name}")
  string(STRIP "${mexft_mex_name}" MEXFT_PLUGIN_MEX_NAME_${mexft_name})
  file(STRINGS "${mexft_out}/modules.txt" mexft_modules)
  foreach(mexft_module ${mexft_modules})
    list(APPEND MEXFT_MODULES "${mexft_name}/${mexft_module}")
  endforeach()
endforeach()
if(NOT Python3_EXECUTABLE)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
endif()

# ---- Training Mode CE, compiled natively (tmce/) ----
# TM-CE's own C, against MexTK headers regenerated for the native layouts (tools/tmce/gen_mextk.py).
# Each module is linked on its own as on the console, where each is a separate .dat file: its
# globals stay private, its exports get the module's prefix, and its MexTK calls are renamed to the
# decomp functions at the same console addresses (tools/tmce/link_module.py).
set(TMCE "${CMAKE_CURRENT_SOURCE_DIR}/tmce")
get_filename_component(TMCE_TOOLCHAIN_BIN "${CMAKE_C_COMPILER}" DIRECTORY)
# No debug info: TM-CE declares types with the decomp's names (ColorOverlay, CollData...), and the
# layout tools (tools/tmce/gdb_decomp_info.py) must find only the decomp's in melee_game.dbg.
set(TMCE_FLAGS -O2 -g0 -funsigned-char -fno-strict-aliasing -fwrapv -mcmodel=small
  -fno-builtin -ffp-contract=on -w)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND TMCE_FLAGS -fPIC -fvisibility=hidden -fno-tree-sra)
endif()
if(MU_NATIVE_MAC_ARM64)
  list(APPEND TMCE_FLAGS -DMU_NATIVE_MAC_ARM64 -ffixed-x18 -fno-stack-protector)
else()
  list(APPEND TMCE_FLAGS -mno-ms-bitfields)
  if(MELEE_CPU_BASELINE STREQUAL "AVX2")
    list(APPEND TMCE_FLAGS -mavx2 -mfma)
  elseif(MELEE_CPU_BASELINE STREQUAL "AVX")
    list(APPEND TMCE_FLAGS -mavx)
  endif()
endif()
# -DMU_TMCE=OFF leaves Training Mode CE out: its modules and its game-side hooks (shim/mu_tmce*.c)
# are not built, and shim/mu_tmce_off.c gives each hook the decomp calls a body that does nothing
# (mu_tmce_active() and mu_tmce_enabled() return 0), so the game plays as it does without TM-CE's
# disc. m-ex's runtime (tmce/mex) and the MexTK headers are built either way: the fighters use them.
option(MU_TMCE "Build Training Mode CE into the game" ON)
if(MU_TMCE)
  list(REMOVE_ITEM SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_tmce_off.c")
else()
  foreach(removed mu_tmce.c mu_tmce_codes.c mu_tmce_enabled.c mu_tmce_ess.c mu_tmce_event.c mu_tmce_legacy.c
                  mu_tmce_menu.c mu_tmce_osd.c)
    list(REMOVE_ITEM SHIM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/shim/${removed}")
  endforeach()
endif()
if(MU_TMCE)
  # TM-CE's own C is not kept in this repository. Configuring fetches the upstream commit pinned in
  # tmce/upstream.txt (that commit alone, by its full hash, into TMCE_UPSTREAM_DIR; nothing when it
  # is already there, so later builds need no network) and checks it against the two hashes
  # recorded there: the src/ files the build takes, and the ASM/ folder whose patches the native
  # hooks port by hand. The build then makes the native source in tmce/src of the build tree
  # (tools/tmce/prepare_src.py: upstream's files, native_edits.py, native_fixes.patch).
  set(TMCE_UPSTREAM_DIR "${CMAKE_CURRENT_BINARY_DIR}/tmce-upstream" CACHE PATH
    "A git repository holding Training Mode CE's pinned commit (fetched into it when missing)")
  find_package(Git REQUIRED)
  set(TMCE_TOOLS "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/tmce")
  set(TMCE_PREPARE "${CMAKE_COMMAND}" -E env "TMCE_GIT=${GIT_EXECUTABLE}"
    "${Python3_EXECUTABLE}" "${TMCE_TOOLS}/prepare_src.py" --upstream "${TMCE_UPSTREAM_DIR}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TMCE}/upstream.txt")
  execute_process(COMMAND ${TMCE_PREPARE} --fetch --verify
    RESULT_VARIABLE tmce_result OUTPUT_VARIABLE tmce_out ERROR_VARIABLE tmce_err
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
  if(NOT tmce_result EQUAL 0)
    message(FATAL_ERROR "${tmce_err}${tmce_out}\n"
      "(Configuring with -DMU_TMCE=OFF builds the game without Training Mode CE.)")
  endif()
  message(STATUS "${tmce_out}")
  execute_process(COMMAND ${TMCE_PREPARE} --list OUTPUT_VARIABLE TMCE_SRC_FILES
    OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  set(TMCE_SRC "${CMAKE_CURRENT_BINARY_DIR}/tmce/src")
  list(TRANSFORM TMCE_SRC_FILES PREPEND "${TMCE_SRC}/" OUTPUT_VARIABLE TMCE_SRC_OUTPUTS)
  add_custom_command(OUTPUT ${TMCE_SRC_OUTPUTS}
    COMMAND ${TMCE_PREPARE} --out "${TMCE_SRC}"
    DEPENDS "${TMCE}/upstream.txt" "${TMCE_TOOLS}/prepare_src.py" "${TMCE_TOOLS}/tmce_upstream.py"
            "${TMCE_TOOLS}/native_edits.py" "${TMCE_TOOLS}/native_fixes.patch"
    COMMENT "Training Mode CE: the native source from upstream"
    VERBATIM)
  add_custom_target(tmce_src DEPENDS ${TMCE_SRC_OUTPUTS})
  # The game's TM/ data files: upstream's dats/ at the pin, checked against its dats-sha256, into
  # TM/ beside melee_game.dll (the install and release scripts copy the folder with the game).
  # The native game has TM-CE's code built in, so it needs only their data. Never committed.
  execute_process(COMMAND ${TMCE_PREPARE} --list-dats OUTPUT_VARIABLE TMCE_DAT_FILES
    OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  list(TRANSFORM TMCE_DAT_FILES PREPEND "${CMAKE_CURRENT_BINARY_DIR}/TM/" OUTPUT_VARIABLE TMCE_DAT_OUTPUTS)
  add_custom_command(OUTPUT ${TMCE_DAT_OUTPUTS}
    COMMAND ${TMCE_PREPARE} --dats "${CMAKE_CURRENT_BINARY_DIR}/TM"
    DEPENDS "${TMCE}/upstream.txt" "${TMCE_TOOLS}/prepare_src.py" "${TMCE_TOOLS}/tmce_upstream.py"
    COMMENT "Training Mode CE: the TM/ data files from upstream"
    VERBATIM)
  add_custom_target(tmce_dats DEPENDS ${TMCE_DAT_OUTPUTS})
  # The same check as a test, against whatever TMCE_UPSTREAM_DIR now holds.
  add_test(NAME tmce_upstream_pin COMMAND ${TMCE_PREPARE} --verify)
endif()
set(TMCE_OBJECTS)
function(tmce_module name exports)
  cmake_parse_arguments(M "" "" "SOURCES;KEEP" ${ARGN})
  add_library(tmce_${name}_objs OBJECT ${M_SOURCES})
  target_compile_definitions(tmce_${name}_objs PRIVATE MU_NATIVE)
  target_include_directories(tmce_${name}_objs PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")  # mu_gxpipe.h
  target_compile_options(tmce_${name}_objs PRIVATE ${TMCE_FLAGS})
  set_target_properties(tmce_${name}_objs PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  set(keep)
  foreach(k ${M_KEEP})
    list(APPEND keep --keep "${k}")
  endforeach()
  set(out "${CMAKE_CURRENT_BINARY_DIR}/tmce_${name}.o")
  add_custom_command(OUTPUT "${out}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/tmce/link_module.py"
            --ld "${CMAKE_LINKER}" --nm "${CMAKE_NM}" --objcopy "${CMAKE_OBJCOPY}" --name ${name} --exports "${exports}"
            ${keep} --redefine "${TMCE}/MexTK/mextk_redefine.txt" --out "${out}" $<TARGET_OBJECTS:tmce_${name}_objs>
    DEPENDS tmce_${name}_objs $<TARGET_OBJECTS:tmce_${name}_objs> "${TMCE}/MexTK/mextk_redefine.txt"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/tmce/link_module.py"
    COMMAND_EXPAND_LISTS VERBATIM)
  set(TMCE_OBJECTS ${TMCE_OBJECTS} "${out}" PARENT_SCOPE)
endfunction()
# m-ex's C library and argument-order wrappers, for all code built against the MexTK headers.
tmce_module(mexrt - SOURCES "${TMCE}/mex/mex_runtime.c" KEEP "mex_*")
if(MU_TMCE)
  # The runtime: the loader and the native parts written against TM-CE's own types (the original
  # UnclePunch events in C, the on-screen displays).
  file(GLOB TMCE_NATIVE_SOURCES CONFIGURE_DEPENDS "${TMCE}/native/*.c")
  tmce_module(runtime - SOURCES ${TMCE_NATIVE_SOURCES} KEEP "mu_tmce_*" "MEX_*")
  tmce_module(eventMenu "${TMCE}/MexTK/tmFunction.txt" SOURCES
    "${TMCE_SRC}/events.c" "${TMCE_SRC}/menu.c" "${TMCE_SRC}/osds.c" "${TMCE_SRC}/savestate_v1.c")
  tmce_module(labCSS "${TMCE}/MexTK/cssFunction.txt" SOURCES "${TMCE_SRC}/lab_css.c")
  set(TMCE_EVENTS lab lcancel ledgedash wavedash powershield dthrowknee edgeguard fc sweetspot laserland eggs techchase slalom)
  foreach(ev ${TMCE_EVENTS})
    tmce_module(${ev} "${TMCE}/MexTK/evFunction.txt" SOURCES "${TMCE_SRC}/${ev}.c")
  endforeach()
  foreach(m runtime eventMenu labCSS ${TMCE_EVENTS})
    add_dependencies(tmce_${m}_objs tmce_src)
    # Upstream's files include "../MexTK/mex.h" (a sibling folder there): found from tmce/MexTK.
    # The runtime includes "../src/events.h": found from the build tree's tmce/src. (tmce/native's
    # headers stay as they are: they are part of the fighter plugins' layout id, mexft_abi.py.)
    # The files' names in the code are the ones they had when they were kept in tmce/src.
    target_compile_options(tmce_${m}_objs PRIVATE "-iquote${TMCE}/MexTK" "-iquote${TMCE_SRC}"
      "-ffile-prefix-map=${TMCE_SRC}=./sourceport/game/tmce/src")
  endforeach()
endif()
# The m-ex fighters prepared from their MexTK C (mexft/): the fighter's
# own code and each of its articles, a module each.
foreach(mexft_entry ${MEXFT_MODULES})
  get_filename_component(mexft_module "${mexft_entry}" NAME)
  set(mexft_dir "${CMAKE_CURRENT_BINARY_DIR}/mexft/${mexft_entry}")
  file(GLOB mexft_prepared "${mexft_dir}/src/*.c")
  tmce_module(${mexft_module} "${mexft_dir}/exports.txt" SOURCES ${mexft_prepared})
  # Callback slots whose MexTK type changed between m-ex versions (an IASA kept as int or void):
  # the same function pointer either way, so GCC 14's error is only a warning here.
  target_compile_options(tmce_${mexft_module}_objs PRIVATE -Wno-error=incompatible-pointer-types)
  target_include_directories(tmce_${mexft_module}_objs PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/mexft/overlay")
  get_filename_component(mexft_fighter "${mexft_entry}" DIRECTORY)
  list(REMOVE_ITEM TMCE_OBJECTS "${CMAKE_CURRENT_BINARY_DIR}/tmce_${mexft_module}.o")
  list(APPEND MEXFT_PLUGIN_MODULES_${mexft_fighter} "${CMAKE_CURRENT_BINARY_DIR}/tmce_${mexft_module}.o")
endforeach()
set_source_files_properties(${TMCE_OBJECTS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_library(melee_game SHARED ${GAME_SOURCES} ${LIBC_SOURCES} ${SDK_SOURCES} ${SHIM_SOURCES} $<TARGET_OBJECTS:sdk_math>
  ${TMCE_OBJECTS})
set_target_properties(melee_game PROPERTIES PREFIX "" C_STANDARD 11 C_EXTENSIONS ON EXCLUDE_FROM_ALL ON)
target_link_libraries(melee_game PRIVATE game_flags)
option(MU_GAME_LINK_AUDIT "Report garbage-collected game sections" OFF)
option(MU_GAME_COVERAGE "Collect gcov data for native game code and its fixtures" OFF)
if(MU_GAME_LINK_AUDIT AND MU_GAME_COVERAGE)
  message(FATAL_ERROR "Use separate build folders for the link audit and gcov")
endif()
if(MU_GAME_LINK_AUDIT)
  foreach(target IN ITEMS melee_game sdk_math)
    target_compile_options(${target} PRIVATE -ffunction-sections -fdata-sections)
    if(WIN32)
      # PE's retained .pdata entries otherwise keep their .text sections alive.
      target_compile_options(${target} PRIVATE -fno-asynchronous-unwind-tables -fno-unwind-tables)
    endif()
  endforeach()
  target_link_options(melee_game PRIVATE -Wl,--gc-sections,--print-gc-sections)
endif()
if(MU_GAME_COVERAGE)
  # Keep the decomp, imported TM-CE objects, and fighter modules at their normal build flags.
  set_property(SOURCE ${SHIM_SOURCES} math/sdk_math.c math/estimates.c APPEND PROPERTY
    COMPILE_OPTIONS --coverage -fprofile-abs-path -fprofile-update=atomic)
  set_property(SOURCE shim/mu_entry.c APPEND PROPERTY COMPILE_DEFINITIONS MU_GAME_COVERAGE)
  if(WIN32)
    # The MSVC host normally loads the game without MinGW's bin directory on PATH.
    target_link_libraries(melee_game PRIVATE gcov "-Wl,-Bstatic" winpthread "-Wl,-Bdynamic")
  else()
    target_link_options(melee_game PRIVATE --coverage)
  endif()
endif()
include(../cmake/game_abi.cmake)
mu_game_abi_sources("${CMAKE_CURRENT_SOURCE_DIR}/../.." shim/mu_entry.c)
if(NOT MU_TMCE)
  # Fighter plugins call the C library's sqrtf by name (MexTK's math.h); without TM-CE's modules
  # nothing else in the library brings it in, and a plugin that needs it would be refused.
  target_link_options(melee_game PRIVATE -Wl,--undefined=sqrtf)
else()
  add_dependencies(melee_game tmce_dats)   # the game and its TM/ data files, built together
endif()

# Right after MEM1 (see port/app/source_host.cpp): the image's statics then have physical addresses
# GX can hold. The debug information goes to melee_game.dbg so the loaded image stays small enough
# to fit below 64 MB physical; addr2line reads the .dbg.
target_link_options(melee_game PRIVATE ${LOW_IMAGE_LINK_OPTIONS}
  "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/melee_game.map")
if(WIN32)
  # The build id names this exact image: a fighter plugin is linked against its addresses.
  target_link_options(melee_game PRIVATE -Wl,--image-base,0x82800000 -Wl,--build-id)
else()
  target_link_libraries(melee_game PRIVATE m)
  set(MU_ELF_LAYOUT "${CMAKE_CURRENT_BINARY_DIR}/game-layout.ld")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/game-linux-layout.ld" "${MU_ELF_LAYOUT}" @ONLY)
  target_link_options(melee_game PRIVATE "-Wl,-Ttext-segment=${MU_GAME_IMAGE_BASE}"
    "-Wl,-T,${MU_ELF_LAYOUT}" ${MU_ELF_PAGE_FLAGS})
  set_property(TARGET melee_game APPEND PROPERTY LINK_DEPENDS "${MU_ELF_LAYOUT}")
  if(NOT MU_NATIVE_MAC_ARM64)
    add_test(NAME native_elf_game_load COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/../tools/check_elf_load.py" $<TARGET_FILE:melee_game>)
  endif()
endif()
if(NOT MU_GAME_LINK_AUDIT)
  add_custom_command(TARGET melee_game POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" --only-keep-debug $<TARGET_FILE:melee_game> $<TARGET_FILE_DIR:melee_game>/melee_game.dbg
    COMMAND "${CMAKE_OBJCOPY}" --strip-debug --add-gnu-debuglink=$<TARGET_FILE_DIR:melee_game>/melee_game.dbg $<TARGET_FILE:melee_game>
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/check_game_image.py"
            $<TARGET_FILE:melee_game> --base ${MU_GAME_IMAGE_BASE} --limit ${MU_GAME_IMAGE_LIMIT} ${MU_GAME_MACHINE_ARGS}
    # The sound driver's whole state, left out of rollback snapshots as a console savestate does.
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/snapshot_audio_ranges.py"
            "${CMAKE_CURRENT_BINARY_DIR}/melee_game.map" ${MU_GAME_IMAGE_BASE} $<TARGET_FILE_DIR:melee_game>/melee_game.snapexcl
            $<TARGET_FILE:melee_game>
    VERBATIM)
endif()

# ---- fighter plugins ----
# What the game reads to link a fighter plugin (mexft/mexft_plugins.c): its own symbols by name,
# beside the library and of the same build.
if(WIN32 AND NOT MU_GAME_LINK_AUDIT)
  add_custom_command(TARGET melee_game POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_syms.py"
            --nm "${CMAKE_NM}" --library $<TARGET_FILE:melee_game>
            --out $<TARGET_FILE_DIR:melee_game>/melee_game.syms $<TARGET_FILE_DIR:melee_game>/melee_game.dbg
    VERBATIM)
endif()
# Each generated fighter as fighters/<name>.mufighter beside the library: its modules and its
# descriptor as one relocatable object (tools/mexft/mexft_plugin.py). It depends on the layouts
# it was compiled with (mexft_abi.h), not on a build of the library.
if(WIN32 AND MEXFT_PLUGIN_NAMES)
  set(MEXFT_PLUGIN_FILES)
  foreach(mexft_name ${MEXFT_PLUGIN_NAMES})
    add_library(mexft_desc_${mexft_name} OBJECT "${CMAKE_CURRENT_BINARY_DIR}/mexft/${mexft_name}/mexft_${mexft_name}.c")
    target_link_libraries(mexft_desc_${mexft_name} PRIVATE game_flags)
    set_target_properties(mexft_desc_${mexft_name} PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
    set(mexft_plugin_file "${CMAKE_CURRENT_BINARY_DIR}/fighters/${mexft_name}.mufighter")
    add_custom_command(OUTPUT "${mexft_plugin_file}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_plugin.py"
              --gcc "${CMAKE_C_COMPILER}" --ld "${CMAKE_LINKER}" --objcopy "${CMAKE_OBJCOPY}" --nm "${CMAKE_NM}"
              --header-dir "${CMAKE_CURRENT_SOURCE_DIR}/mexft" --abi-dir "${CMAKE_CURRENT_BINARY_DIR}/mexft/abi"
              --name ${mexft_name} --fighter "mu_mexft_${mexft_name}=${MEXFT_PLUGIN_MEX_NAME_${mexft_name}}"
              --out "${mexft_plugin_file}" ${MEXFT_PLUGIN_MODULES_${mexft_name}} $<TARGET_OBJECTS:mexft_desc_${mexft_name}>
      DEPENDS ${MEXFT_PLUGIN_MODULES_${mexft_name}} $<TARGET_OBJECTS:mexft_desc_${mexft_name}>
              "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/mexft/mexft_plugin.py" "${CMAKE_CURRENT_SOURCE_DIR}/mexft/mexft_plugin.h"
              "${CMAKE_CURRENT_BINARY_DIR}/mexft/abi/mexft_abi.h"
      COMMAND_EXPAND_LISTS VERBATIM)
    list(APPEND MEXFT_PLUGIN_FILES "${mexft_plugin_file}")
  endforeach()
  add_custom_target(mexft_plugins DEPENDS ${MEXFT_PLUGIN_FILES})
endif()

# Record the actual configured game inputs for the source-only package audit.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/native-game-sources.txt"
  CONTENT "$<JOIN:$<TARGET_PROPERTY:melee_game,SOURCES>,\n>\n$<JOIN:$<TARGET_PROPERTY:sdk_math,SOURCES>,\n>\n")

if(NOT NUCLEUS_PUBLIC_BUILD AND EXISTS "${REPO}/tools/check_mod_boundary.py")
  set(boundary_args)
  if(CMAKE_GENERATOR STREQUAL "Ninja")
    set(boundary_args --build "${CMAKE_CURRENT_BINARY_DIR}" --image $<TARGET_FILE:melee_game>
      --link-map "${CMAKE_CURRENT_BINARY_DIR}/melee_game.map" --nm "${CMAKE_NM}")
  endif()
  add_test(NAME native_mod_boundary COMMAND "${Python3_EXECUTABLE}" -B
    "${REPO}/tools/check_mod_boundary.py" game ${boundary_args})
endif()

# Extract the actual Training exit routine, so an absent CPU exercises the same code that ships.
set(MU_TRAINING_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/training_select_body.h")
add_custom_command(OUTPUT "${MU_TRAINING_FIXTURE}"
  COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/native_major_fixture.py"
          "${D}/src/melee/gm/gmtrainingmode.c" "${MU_TRAINING_FIXTURE}" --function gm_801B1C24
  DEPENDS "${D}/src/melee/gm/gmtrainingmode.c" "${REPO}/tools/native_major_fixture.py" VERBATIM)
add_executable(mu_training_select_test EXCLUDE_FROM_ALL tests/training_select.c "${MU_TRAINING_FIXTURE}")
target_include_directories(mu_training_select_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(mu_training_select_test PRIVATE -UNDEBUG)
add_test(NAME native_training_select COMMAND mu_training_select_test)

set(MU_FIGHTER_SCREEN_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/fighter_screen_position_body.h")
add_custom_command(OUTPUT "${MU_FIGHTER_SCREEN_FIXTURE}"
  COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/native_major_fixture.py"
          "${D}/src/melee/if/ifnametag.c" "${MU_FIGHTER_SCREEN_FIXTURE}" --function mu_fighter_screen_position
  DEPENDS "${D}/src/melee/if/ifnametag.c" "${REPO}/tools/native_major_fixture.py" VERBATIM)
add_executable(mu_fighter_screen_position_test EXCLUDE_FROM_ALL tests/fighter_screen_position.c "${MU_FIGHTER_SCREEN_FIXTURE}")
target_include_directories(mu_fighter_screen_position_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(mu_fighter_screen_position_test PRIVATE -UNDEBUG)
add_test(NAME native_fighter_screen_position COMMAND mu_fighter_screen_position_test)

set(MU_SIS_STACK_FIXTURES)
foreach(MU_SIS_STACK_FUNCTION HSD_SisLib_803A7684 HSD_SisLib_803A7F0C sisRejectInvalidCursor)
  set(MU_SIS_STACK_BODY "${CMAKE_CURRENT_BINARY_DIR}/${MU_SIS_STACK_FUNCTION}_body.h")
  add_custom_command(OUTPUT "${MU_SIS_STACK_BODY}"
    COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/native_major_fixture.py"
            "${D}/src/sysdolphin/baselib/hsd_3A76.c" "${MU_SIS_STACK_BODY}" --function "${MU_SIS_STACK_FUNCTION}"
    DEPENDS "${D}/src/sysdolphin/baselib/hsd_3A76.c" "${REPO}/tools/native_major_fixture.py" VERBATIM)
  list(APPEND MU_SIS_STACK_FIXTURES "${MU_SIS_STACK_BODY}")
endforeach()
add_executable(mu_sis_state_stack_test EXCLUDE_FROM_ALL tests/sis_state_stack.c ${MU_SIS_STACK_FIXTURES})
target_include_directories(mu_sis_state_stack_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(mu_sis_state_stack_test PRIVATE -UNDEBUG)
add_test(NAME native_sis_state_stack COMMAND mu_sis_state_stack_test)

function(mu_boundary_fixture name source)
  set(bodies)
  foreach(fn IN LISTS ARGN)
    set(body "${CMAKE_CURRENT_BINARY_DIR}/${fn}_body.h")
    add_custom_command(OUTPUT "${body}"
      COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/native_major_fixture.py" "${source}" "${body}" --function "${fn}"
      DEPENDS "${source}" "${REPO}/tools/native_major_fixture.py" VERBATIM)
    list(APPEND bodies "${body}")
  endforeach()
  add_executable(mu_${name}_test EXCLUDE_FROM_ALL tests/${name}.c ${bodies})
  target_include_directories(mu_${name}_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_options(mu_${name}_test PRIVATE -UNDEBUG)
  add_test(NAME native_${name} COMMAND mu_${name}_test)
endfunction()
mu_boundary_fixture(hud_nana "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_hud_scale.c" mu_live_fighter mu_nana_damage)
mu_boundary_fixture(training_shortcut "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_training_queue.c" queue_shortcut)
target_link_libraries(mu_training_shortcut_test PRIVATE game_flags)
mu_boundary_fixture(practice_destination "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_practice.c"
  mu_practice_resolve_pending_mode mu_practice_enter_mode)
mu_boundary_fixture(boot_match_destination "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_boot_match.c" mu_boot_match_resolve)
mu_boundary_fixture(boot_match_request "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_match.c" mu_boot_match_requested)
target_include_directories(mu_boot_match_request_test PRIVATE "${REPO}/port/runtime/abi")
mu_boundary_fixture(skin_cycle_bridge "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_content.c" mu_skin_cycle)
mu_boundary_fixture(costume_parts "${D}/src/melee/ft/ftparts.c" ftParts_80074D7C ftParts_80074CA0)
# Name entry's random and refused name lists: the Japanese disc's 483 names load, a longer list is cut.
# The table size is mnname.c's own #define (native_major_fixture.py copies a define as it does a function).
mu_boundary_fixture(name_lists "${D}/src/melee/mn/mnname.c"
  MN_NAME_ARCHIVE_LIST_MAX mnName_ConvertAutoNames mnName_ConvertNotAllowedNames mnName_LoadArchiveNameLists)
# The sound scripts and banks follow the content view: a mod disc's sounds stay right after an online match.
mu_boundary_fixture(audio_follow_view "${D}/src/melee/lb/lbaudio_ax.c"
  mu_audio_name mu_audio_entry mu_audio_follow_view)
# A fighter's raw preloaded animation file is read where it is now, after a heap compaction moved it.
mu_boundary_fixture(preload_follow "${D}/src/melee/lb/lbdvd.c" lbDvd_FollowPreloadedFile)
set_target_properties(mu_preload_follow_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_link_libraries(mu_preload_follow_test PRIVATE game_flags)
mu_boundary_fixture(stage_item_link "${D}/src/melee/it/kinds/itwhitebea.c" mu_whitebea_block_alive mu_whitebea_validate_block)
# A trophy whose model is not on the disc plays with an empty root, child and sibling (Hero88go c7ab30e5).
mu_boundary_fixture(trophy_stand_in "${D}/src/melee/it/kinds/itcoin.c" it_802F2094 it_802F13B4)
# Mushroom Kingdom II: Birdo before her part's spawner keeps the same draw and call order (Hero88go c6f53f3a).
mu_boundary_fixture(inishie2_birdo "${D}/src/melee/gr/grinishie2.c" test_random grInishie2_801FD448)
# The F-Zero cars read their animation from their own row of the stage file's model table (issue 253).
mu_boundary_fixture(fzero_car_anim "${D}/src/melee/gr/grfzerocar.c" setup_car_child)
mu_boundary_fixture(envelope_ready "${D}/src/sysdolphin/baselib/pobj.c" PObjNativeEnvelopeReady)
mu_boundary_fixture(fod_scenery "${D}/src/melee/gr/grizumi.c"
  mu_fod_joint_uses_image mu_fod_scenery_plan mu_fod_draw_scenery mu_fod_render_reflection_scene)
# The Mods menu hides disabled Fighters and dims other disabled categories in Browse.
mu_boundary_fixture(mods_release "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_mods_menu.c"
  category_on category_visible mu_mods_menu_category category_row mu_mods_menu_rows mu_mods_menu_available mu_mods_menu_describe)
mu_boundary_fixture(connect_code "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_training_queue.c" select_code_glyph)
target_link_libraries(mu_connect_code_test PRIVATE game_flags)
mu_boundary_fixture(menu_description "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_menu_label.c"
  draw_description encode_description_line draw_ascii_description
  mu_menu_description_lines mu_menu_description_event mu_menu_description_catalog
  mu_slippi_menu_description)
set(MU_MAIN_MENU_SOURCE "${D}/src/melee/mn/mnmain.c")
target_sources(mu_menu_description_test PRIVATE "${MU_MAIN_MENU_DESCRIPTION_BODY}")

# The checks the game runs on a stage's collision and a particle bank pair from a mod file, built
# from the production functions with the game's own types (big-endian disc structs, 32-bit disc
# pointers: the fixtures' data lies in the low image).
function(mu_data_check_fixture name source)
  mu_boundary_fixture(${name} "${source}" ${ARGN})
  set_target_properties(mu_${name}_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  target_link_libraries(mu_${name}_test PRIVATE game_flags)
  target_link_options(mu_${name}_test PRIVATE ${LOW_TEST_LINK_OPTIONS})
endfunction()
mu_data_check_fixture(stage_collision_check "${D}/src/melee/mp/mplib.c" mpRangeOk mpCollDataCheck)
mu_data_check_fixture(particle_bank_check "${D}/src/sysdolphin/baselib/particle.c"
  ps_word ps_room ps_offset ps_banks_check)
mu_data_check_fixture(particle_draw "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_player_fx.c"
  particle_bytes particle_dirty_pages particle_pages particle_init particle_enable particle_forget
  particle_slot particle_draw particle_mark_dirty particle_color
  mu_fx_particle_remove mu_fx_particle_recolored mu_fx_particle_command mu_fx_particle_colors
  mu_fx_particle_snapshot)
set(particle_ranges "${CMAKE_CURRENT_BINARY_DIR}/mu_snapshot_ranges_body.h")
add_custom_command(OUTPUT "${particle_ranges}"
  COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/native_major_fixture.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/shim/mu_exclusions.c" "${particle_ranges}" --function mu_snapshot_ranges
  DEPENDS shim/mu_exclusions.c "${REPO}/tools/native_major_fixture.py" VERBATIM)
add_library(mu_particle_draw_engine OBJECT EXCLUDE_FROM_ALL tests/particle_draw_engine.cpp
  "${REPO}/port/runtime/hle/native_savestate.cpp")
target_include_directories(mu_particle_draw_engine PRIVATE "${REPO}/port/runtime/hle")
set_target_properties(mu_particle_draw_engine PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_sources(mu_particle_draw_test PRIVATE "${particle_ranges}" $<TARGET_OBJECTS:mu_particle_draw_engine>)
set_target_properties(mu_particle_draw_test PROPERTIES LINKER_LANGUAGE CXX)
if(WIN32)
  # The C++ runtime also needs winpthread, which CTest may not find on PATH.
  target_link_options(mu_particle_draw_test PRIVATE -static)
endif()

add_test(NAME native_collision_geometry
  COMMAND "${Python3_EXECUTABLE}" "${REPO}/tools/check_collision_geometry.py" "${D}/src/melee/lb/lbcollision.c")

add_executable(mu_ranked_day_test EXCLUDE_FROM_ALL tests/ranked_day.c shim/mu_ranked_day.c)
set_target_properties(mu_ranked_day_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_compile_options(mu_ranked_day_test PRIVATE -UNDEBUG)
target_include_directories(mu_ranked_day_test PRIVATE shim)
add_test(NAME native_ranked_day COMMAND mu_ranked_day_test)

add_executable(mu_color_overlays_test EXCLUDE_FROM_ALL tests/color_overlays.c shim/mu_color_overlay_draw.c)
target_link_libraries(mu_color_overlays_test PRIVATE game_flags)
target_compile_options(mu_color_overlays_test PRIVATE -UNDEBUG)
add_test(NAME native_color_overlays COMMAND mu_color_overlays_test)

add_executable(mu_shield_color_test EXCLUDE_FROM_ALL tests/shield_color.c)
target_link_libraries(mu_shield_color_test PRIVATE game_flags)
target_compile_options(mu_shield_color_test PRIVATE -UNDEBUG)
add_test(NAME native_shield_color COMMAND mu_shield_color_test)

# Build every registered executable fixture, including normally excluded targets, before CTest.
get_property(MU_GAME_DIRECTORY_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(MU_GAME_TEST_TARGETS)
foreach(mu_target IN LISTS MU_GAME_DIRECTORY_TARGETS)
  get_target_property(mu_target_type "${mu_target}" TYPE)
  if(mu_target_type STREQUAL "EXECUTABLE" AND mu_target MATCHES "^mu_.*_test$")
    list(APPEND MU_GAME_TEST_TARGETS "${mu_target}")
    # Tests that compile game code need the same math library as melee_game (e.g. synth_bank's sqrtf).
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_link_libraries("${mu_target}" PRIVATE m)
    endif()
    if(MU_GAME_COVERAGE)
      target_compile_options("${mu_target}" PRIVATE --coverage -fprofile-abs-path -fprofile-update=atomic)
      target_link_options("${mu_target}" PRIVATE --coverage)
    endif()
  endif()
endforeach()
add_custom_target(mu_game_tests DEPENDS melee_game mu_disc_offset_probes ${MU_GAME_TEST_TARGETS})
