# The Windows host: melee_source.exe (the Source Port, with melee_game.dll from sourceport/game) and
# its runtime.
cmake_minimum_required(VERSION 3.15)
include("../sourceport/cmake/game_abi.cmake")
include(mods/legacy_mods.cmake)
mu_label_tests_at_end()   # port/tests/test_labels.cmake

# Define the probe beside the client so it shares the generated files and source properties.
function(mu_add_client_probe target source)
  if(NUCLEUS_PUBLIC_BUILD)
    return()
  endif()
  get_target_property(startup_sources melee_source SOURCES)
  add_executable(${target} WIN32 EXCLUDE_FROM_ALL ${startup_sources}
    "${PROJECT_SOURCE_DIR}/${source}")
  target_include_directories(${target} PRIVATE "$<TARGET_PROPERTY:melee_source,INCLUDE_DIRECTORIES>")
  target_compile_definitions(${target} PRIVATE "$<TARGET_PROPERTY:melee_source,COMPILE_DEFINITIONS>" MU_STARTUP_TEST)
  target_compile_options(${target} PRIVATE "$<TARGET_PROPERTY:melee_source,COMPILE_OPTIONS>")
  target_link_libraries(${target} PRIVATE "$<TARGET_PROPERTY:melee_source,LINK_LIBRARIES>")
endfunction()

function(mu_add_startup_probe)
  mu_add_client_probe(port_startup_probe port/tests/startup_probe.cpp)
endfunction()

function(mu_msvc_boundary_dependencies target)
  if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES)
      file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mod-boundary/${config}")
    endforeach()
    # ccache can restore an individual dependency file on a hit. MSVC's
    # directory form leaves ccache guessing which file the compiler wrote.
    target_compile_options(${target} PRIVATE
      "SHELL:/sourceDependencies \"${CMAKE_CURRENT_BINARY_DIR}/mod-boundary/$<CONFIG>/%(Filename)%(Extension).json\"")
  endif()
endfunction()

function(mu_msvc_boundary_test)
  if(NOT NUCLEUS_PUBLIC_BUILD AND CMAKE_GENERATOR MATCHES "^(Visual Studio|Ninja)"
      AND EXISTS "${PROJECT_SOURCE_DIR}/tools/check_mod_boundary.py")
    if(CMAKE_GENERATOR MATCHES "^Ninja")
      foreach(target melee_source runtime runtime_legacy_mods)
        if(TARGET ${target})
          set_property(TARGET ${target} PROPERTY EXPORT_COMPILE_COMMANDS ON)
        endif()
      endforeach()
    endif()
    find_program(MU_BOUNDARY_NM NAMES llvm-nm nm HINTS "C:/toolchains/mingw64/bin")
    set(nm_argument)
    if(MU_BOUNDARY_NM)
      set(nm_argument --nm "${MU_BOUNDARY_NM}")
    endif()
    add_test(NAME port_mod_boundary_build COMMAND "${Python3_EXECUTABLE}" -B
      "${PROJECT_SOURCE_DIR}/tools/check_mod_boundary.py" host --build "${CMAKE_BINARY_DIR}"
      --image "$<TARGET_FILE:melee_source>" --link-map "$<TARGET_FILE_DIR:melee_source>/melee_source.map"
      --config "$<CONFIG>" ${nm_argument})
  endif()
endfunction()
add_test(NAME agent_launch COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/agent_launch_test.py")
# Keep the editor's authored vocabulary and recorded action events as data.
# Embed one line per literal (MSVC has a limit on individual string literals).
set(preview_data "${CMAKE_CURRENT_SOURCE_DIR}/runtime/host/effect_preview.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${preview_data}")
file(READ "${preview_data}" preview_json)
string(REPLACE "\n" ")fx\",\nR\"fx(" preview_rows "${preview_json}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/effect_preview.inc" CONTENT "R\"fx(${preview_rows})fx\"")
set_property(SOURCE runtime/host/cosmetic_effects.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")

# The cosmetic catalog (host::cosmetics, cosmetic_mods.h), one file per part: for the tests that build it
# alone. melee_source takes runtime/host/*.cpp.
set(MU_COSMETIC_SOURCES runtime/host/cosmetic_mods.cpp runtime/host/cosmetic_catalog.cpp
  runtime/host/cosmetic_checks.cpp runtime/host/cosmetic_effects.cpp
  runtime/host/cosmetic_import.cpp runtime/host/cosmetic_card_import.cpp runtime/host/cosmetic_live.cpp
  runtime/host/cosmetic_portraits.cpp runtime/host/cosmetic_profile.cpp runtime/host/cosmetic_publish.cpp
  runtime/host/cosmetic_serve.cpp runtime/host/cosmetic_sounds.cpp runtime/host/cosmetic_stage_pools.cpp
  runtime/host/cosmetic_stage_skins.cpp runtime/host/cosmetic_vault.cpp runtime/host/effect_slots.cpp
  runtime/host/cosmetic_effect_slots.cpp runtime/host/cosmetic_effect_check.cpp
  runtime/host/model_check.cpp      # the structure check every costume and stage file passes
  runtime/gx/gx_texture.cpp
  mods/release_scope.cpp)   # publishing reads the Particles release switch

if(MELEE_BUILD_NATIVE_MAC)
  add_subdirectory(mac)
  if(MU_MENU_ARCHIVES)
    include(tests/menu_mods.cmake)
    target_link_libraries(port_menu_mods_test PRIVATE port_linux_test_platform)
  endif()
  return()
elseif(MELEE_BUILD_NATIVE_LINUX)
  add_subdirectory(linux)
  if(TARGET melee_source)
    include(tests/portable.cmake)
    include(tests/source_game.cmake)
  endif()
  return()
endif()
# The Source Port host (port/app/source_host.h), one file per family of commands and services
# (source_host_internal.h lists what they share): melee_source sources.
set(MU_SOURCE_HOST_SOURCES app/source_host.cpp app/source_host_boot.cpp app/source_host_card.cpp
  app/source_host_console.cpp app/source_host_content.cpp app/source_host_cosmetics.cpp
  app/source_host_disc.cpp app/source_host_lobbies.cpp
  app/mod_content_wiring.cpp app/source_host_mods_menu.cpp
  app/source_host_match_content.cpp app/source_host_online.cpp app/source_host_options.cpp app/source_host_practice.cpp
  app/source_host_replays.cpp app/source_host_roster.cpp app/source_host_savestates.cpp)

# Agent path checks also run from --print-info, before the AVX2 check.
set(MU_USER_DATA_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/runtime/host/user_data.cpp")
add_library(port_user_data OBJECT "${MU_USER_DATA_SOURCE}")
target_compile_features(port_user_data PRIVATE cxx_std_17)
target_compile_options(port_user_data PRIVATE /EHsc)
target_compile_definitions(port_user_data PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

# .slpz replays (port/app/replay_slpz.cpp) and the Zstandard library they use.
include("${CMAKE_CURRENT_SOURCE_DIR}/app/replay_slpz.cmake")
add_executable(port_native_savestate_test tests/native_savestate_test.cpp runtime/hle/native_savestate.cpp)
set(online_checkpoint_fixture "${CMAKE_CURRENT_BINARY_DIR}/online_checkpoint_fixture.inc")
add_custom_command(OUTPUT "${online_checkpoint_fixture}"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/native_major_fixture.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/app/source_host_savestates.cpp" "${online_checkpoint_fixture}"
    --function online_checkpoint_command
  DEPENDS "${PROJECT_SOURCE_DIR}/tools/native_major_fixture.py" app/source_host_savestates.cpp
  VERBATIM)
target_sources(port_native_savestate_test PRIVATE "${online_checkpoint_fixture}")
target_include_directories(port_native_savestate_test PRIVATE runtime/hle runtime/abi "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(port_native_savestate_test PRIVATE cxx_std_17)
add_test(NAME port_native_savestate COMMAND port_native_savestate_test)
foreach(rule seven_unique_tags exact_load_clears_tags missing_load_preserves_state)
  add_test(NAME rollback_${rule} COMMAND port_native_savestate_test ${rule})
endforeach()
add_test(NAME rollback_span_and_capacity_boundaries COMMAND port_native_savestate_test range-capacity-boundaries)
mu_fixture_test(port_savestate_host_boundaries "${CMAKE_CURRENT_SOURCE_DIR}/tests/savestate_host_boundaries_test.py")
add_test(NAME rollback_load_sees_complete_pages_after_reuse COMMAND port_native_savestate_test worker_pages)
add_test(NAME online_frame_one_retry_and_rematch_have_distinct_epochs COMMAND port_native_savestate_test rematch-epoch)
# Test program: Slippi's matchmaking server stood in on loopback (MELEE_TEST_MM_HOST), for room tests.
add_executable(port_mm_standin tests/mm_standin.cpp)
target_include_directories(port_mm_standin PRIVATE third_party)
target_compile_features(port_mm_standin PRIVATE cxx_std_17)
target_compile_options(port_mm_standin PRIVATE /EHsc)
target_compile_definitions(port_mm_standin PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
target_link_libraries(port_mm_standin PRIVATE port_enet)
add_executable(port_slippi_input_suggestions_test tests/slippi_input_suggestions_test.cpp)
target_include_directories(port_slippi_input_suggestions_test PRIVATE runtime/hle)
target_compile_features(port_slippi_input_suggestions_test PRIVATE cxx_std_17)
target_compile_options(port_slippi_input_suggestions_test PRIVATE /EHsc)
mu_built_test(port_slippi_input_suggestions port_slippi_input_suggestions_test)
# Slippi 3.7.0 game-file asset links (hle/slippi_hsd_links.cpp): Slippi's own tests on synthetic archives.
# By hand, --local <GameFiles dir> <extracted disc dir or disc image> [--ref <dir>] resolves the real files.
add_executable(port_slippi_hsd_links_test tests/slippi_hsd_links_test.cpp runtime/hle/slippi_hsd_links.cpp)
target_include_directories(port_slippi_hsd_links_test PRIVATE runtime/hle)
target_compile_features(port_slippi_hsd_links_test PRIVATE cxx_std_17)
target_compile_options(port_slippi_hsd_links_test PRIVATE /EHsc)
mu_built_test(port_slippi_hsd_links port_slippi_hsd_links_test)

add_executable(port_gc_adapter_reset_test tests/gc_adapter_reset_test.cpp runtime/host/phob.cpp)
target_include_directories(port_gc_adapter_reset_test PRIVATE runtime/host runtime/ppc runtime/hle third_party/libusb/libusb)
target_compile_features(port_gc_adapter_reset_test PRIVATE cxx_std_17)
target_compile_options(port_gc_adapter_reset_test PRIVATE /EHsc)
target_compile_definitions(port_gc_adapter_reset_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_gc_adapter_reset_test PRIVATE port_libusb setupapi hid winmm)
add_test(NAME port_gc_adapter_reset COMMAND port_gc_adapter_reset_test)
set_tests_properties(port_gc_adapter_reset PROPERTIES TIMEOUT 10)
# The files a game and the settings window share: one per game, followed game, stale readings, Reset.
add_executable(port_settings_runtime_test tests/settings_runtime_test.cpp runtime/gx/settings_runtime.cpp)
target_include_directories(port_settings_runtime_test PRIVATE runtime/gx runtime/host runtime/hle runtime/ppc third_party)
target_compile_features(port_settings_runtime_test PRIVATE cxx_std_17)
target_compile_options(port_settings_runtime_test PRIVATE /EHsc)
target_compile_definitions(port_settings_runtime_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS MU_SETTINGS_RUNTIME_FIXTURE)
target_link_libraries(port_settings_runtime_test PRIVATE user32)
add_test(NAME port_settings_runtime_window COMMAND port_settings_runtime_test window)
add_test(NAME port_settings_runtime_game COMMAND port_settings_runtime_test game)
add_test(NAME port_settings_runtime_launcher COMMAND port_settings_runtime_test launcher)
set_tests_properties(port_settings_runtime_window port_settings_runtime_game port_settings_runtime_launcher
  PROPERTIES TIMEOUT 20)
# A port dropped for one report and back with the stick held keeps the neutral taken at rest.
add_executable(port_gc_adapter_origin_test tests/gc_adapter_origin_test.cpp runtime/host/phob.cpp)
target_include_directories(port_gc_adapter_origin_test PRIVATE runtime/host runtime/ppc runtime/hle third_party/libusb/libusb)
target_compile_features(port_gc_adapter_origin_test PRIVATE cxx_std_17)
target_compile_options(port_gc_adapter_origin_test PRIVATE /EHsc)
target_compile_definitions(port_gc_adapter_origin_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_gc_adapter_origin_test PRIVATE port_libusb setupapi hid winmm)
add_test(NAME port_gc_adapter_origin COMMAND port_gc_adapter_origin_test)
set_tests_properties(port_gc_adapter_origin PROPERTIES TIMEOUT 10)
add_executable(port_cosmetic_mods_test tests/cosmetic_mods_test.cpp ${MU_COSMETIC_SOURCES} runtime/host/archive_unpack.cpp
  runtime/host/http_client.cpp)
target_include_directories(port_cosmetic_mods_test PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_cosmetic_mods_test PRIVATE cxx_std_17)
target_compile_options(port_cosmetic_mods_test PRIVATE /EHsc)
target_compile_definitions(port_cosmetic_mods_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS MU_TEST_STRICT_ONLINE_STAGES)
target_link_libraries(port_cosmetic_mods_test PRIVATE bcrypt comdlg32 user32)
add_test(NAME port_cosmetic_mods COMMAND port_cosmetic_mods_test)
# Keep the catalog's many small writes in its per-process folder on the build drive.
set_tests_properties(port_cosmetic_mods PROPERTIES ENVIRONMENT "TMP=${CMAKE_CURRENT_BINARY_DIR};TEMP=${CMAKE_CURRENT_BINARY_DIR}")
# The instruction set the game library and the runtime are built for. AVX2 is the default and
# what every release so far has used; it needs Intel Haswell (2013) or AMD Ryzen. "AVX" reaches
# back to 2011, and "SSE2" is every x64 processor ever made. A player on a processor without AVX2
# cannot start the game at all, so this exists to build them something that runs.
# MELEE_CPU_BASELINE and MELEE_ARCH_FLAG are declared at the root CMakeLists.txt, before this
# subdirectory is added, so native_animation (built there) also gets the right /arch flag.
message(STATUS "melee: CPU baseline ${MELEE_CPU_BASELINE}")

# Host runtime: CPU helpers, memory, HLE, host services.
file(GLOB RUNTIME_SOURCES CONFIGURE_DEPENDS runtime/ppc/*.cpp runtime/hle/*.cpp runtime/host/*.cpp runtime/gx/*.cpp)
list(REMOVE_ITEM RUNTIME_SOURCES "${MU_USER_DATA_SOURCE}" ${MU_LEGACY_MOD_SOURCES})
enable_language(C)
file(GLOB ENET_SOURCES third_party/enet/*.c)
add_library(port_enet STATIC ${ENET_SOURCES})
target_include_directories(port_enet PUBLIC third_party/enet/include)
target_compile_definitions(port_enet PRIVATE _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
target_link_libraries(port_enet PUBLIC ws2_32 winmm)
# libusb, as Dolphin uses for the GameCube adapter. Talking to WinUSB directly meant an adapter on
# libusbK or libusb-win32 was invisible to us while Dolphin reported it detected, and players were
# being asked to swap drivers for hardware that already worked. libusb's Windows backend covers all
# three, so an adapter that works in Slippi works here.
add_library(port_libusb STATIC
  third_party/libusb/libusb/core.c
  third_party/libusb/libusb/descriptor.c
  third_party/libusb/libusb/hotplug.c
  third_party/libusb/libusb/io.c
  third_party/libusb/libusb/strerror.c
  third_party/libusb/libusb/sync.c
  third_party/libusb/libusb/os/events_windows.c
  third_party/libusb/libusb/os/threads_windows.c
  third_party/libusb/libusb/os/windows_common.c
  third_party/libusb/libusb/os/windows_usbdk.c
  third_party/libusb/libusb/os/windows_winusb.c)
target_include_directories(port_libusb PUBLIC third_party/libusb/libusb PRIVATE third_party/libusb/msvc)
target_compile_definitions(port_libusb PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_libusb PUBLIC advapi32 ole32 setupapi)
file(STRINGS "${PROJECT_SOURCE_DIR}/VERSION" MELEE_PORT_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/VERSION")
# VERSIONINFO wants the version as four comma separated numbers, not the "0.6.2" string. An
# executable with no version resource at all has no company, product or description for Windows to
# show, which is part of what makes an unsigned binary look like a dropper to SmartScreen and
# Defender: players have had the game quarantined on download. This does not replace signing,
# but it is free and it is a prerequisite for it.
string(REPLACE "." ";" MELEE_VERSION_PARTS "${MELEE_PORT_VERSION}")
list(LENGTH MELEE_VERSION_PARTS MELEE_VERSION_PART_COUNT)
while(MELEE_VERSION_PART_COUNT LESS 4)
  list(APPEND MELEE_VERSION_PARTS "0")
  list(LENGTH MELEE_VERSION_PARTS MELEE_VERSION_PART_COUNT)
endwhile()
list(SUBLIST MELEE_VERSION_PARTS 0 4 MELEE_VERSION_PARTS)
list(JOIN MELEE_VERSION_PARTS "," MELEE_VERSION_COMMAS)
add_library(runtime STATIC ${RUNTIME_SOURCES} mods/dat_archive_normalize.cpp
  $<TARGET_OBJECTS:port_user_data> third_party/slippilib/SlippiGame.cpp)
option(MELEE_DEV_FAST "Use a stable MSVC runtime PCH in uncached Ninja developer builds" OFF)
if(MELEE_DEV_FAST AND MSVC AND CMAKE_GENERATOR MATCHES "^Ninja"
   AND NOT NUCLEUS_PUBLIC_BUILD AND NOT MELEE_CCACHE)
  # The PCH stays outside the compiler cache, which needs independent preprocessor output.
  # Project headers and Windows headers whose macros vary by file stay with their callers.
  target_precompile_headers(runtime PRIVATE
    "$<$<COMPILE_LANGUAGE:CXX>:<algorithm$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<array$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<atomic$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<chrono$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<cstdint$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<filesystem$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<functional$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<string$<ANGLE-R>>"
    "$<$<COMPILE_LANGUAGE:CXX>:<vector$<ANGLE-R>>")
endif()
mu_add_legacy_mods(runtime)
mu_msvc_boundary_dependencies(runtime)
target_compile_definitions(runtime PUBLIC MU_SQUAD=1)
target_compile_definitions(runtime PRIVATE MELEE_PORT_VERSION="${MELEE_PORT_VERSION}"
)
# ASIO output (audio mode 3): the Steinberg ASIO SDK host files only, under the SDK's GPL Version 3
# option (asio.cpp, asiodrivers.cpp, asiolist.cpp; see third_party/asio/README.txt). Windows only. The
# SDK's registry helpers use the ANSI API, so these three build without UNICODE.
if(WIN32)
  set(MELEE_ASIO_SOURCES third_party/asio/asio.cpp third_party/asio/asiodrivers.cpp third_party/asio/asiolist.cpp)
  target_sources(runtime PRIVATE ${MELEE_ASIO_SOURCES})
  set_source_files_properties(${MELEE_ASIO_SOURCES} PROPERTIES COMPILE_OPTIONS "/UUNICODE;/U_UNICODE;/W0")
  target_link_libraries(runtime PUBLIC advapi32)
endif()
target_include_directories(runtime PUBLIC runtime/ppc runtime/host runtime/hle runtime/gx "${PROJECT_SOURCE_DIR}/native" third_party)
target_compile_features(runtime PUBLIC cxx_std_17)
target_compile_options(runtime PRIVATE /EHsc ${MELEE_ARCH_FLAG} /fp:precise /W3)
target_compile_definitions(runtime PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING)
target_link_libraries(runtime PUBLIC port_slpz native_animation port_enet port_libusb bcrypt comdlg32 d3d12 d3d11 dxgi d3dcompiler xinput9_1_0 winmm user32 gdi32 setupapi winusb hid mfplat mfreadwrite mfuuid ole32 shell32 advapi32)

# mu_net: the project's own peer-to-peer session (no Slippi code). Keys, signatures and packet
# sealing come from Monocypher, the transport is ENet. Built where its sources are present.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/runtime/mu_net/session_types.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher/monocypher.c")
add_library(port_monocypher STATIC third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c)
target_include_directories(port_monocypher PUBLIC third_party/monocypher)
add_library(mu_net STATIC runtime/mu_net/session_types.cpp runtime/mu_net/peer_identity.cpp
  runtime/mu_net/session_security.cpp runtime/mu_net/input_transport.cpp runtime/mu_net/peer_connector.cpp
  runtime/mu_net/rollback_session.cpp runtime/mu_net/result_outbox.cpp)
target_include_directories(mu_net PUBLIC runtime/mu_net)
target_compile_features(mu_net PUBLIC cxx_std_17)
target_compile_definitions(mu_net PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(mu_net PRIVATE /EHsc /utf-8)
target_link_libraries(mu_net PUBLIC port_enet PRIVATE port_monocypher bcrypt)
endif()

# WIN32: no console window when the game is double-clicked or started by another program. Command-line
# use still works, because main() reattaches to a parent console when there is one (see app/main.cpp).
# melee_host_exes: the programs that get the shaders and graphics DLLs beside them.
set(melee_host_exes melee_source)
# The source port: the whole application (renderers, sub-frame, input, panel) with the game
# coming from melee_game.dll, built from the decompiled sources by sourceport/game with GCC.
set(NATIVE_RECORDING_CODES "${CMAKE_CURRENT_BINARY_DIR}/native_recording_codes.h")
add_custom_command(OUTPUT "${NATIVE_RECORDING_CODES}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_recording_codes.py" "${NATIVE_RECORDING_CODES}"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/native_recording_codes.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/../tools/gecko.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/../tools/general_ini.py"
          "${CMAKE_CURRENT_SOURCE_DIR}/slippi_sys/GameSettings/GALE01r2.ini"
  VERBATIM)
add_executable(melee_source WIN32 app/main.cpp app/settings_window.cpp ${MU_SOURCE_HOST_SOURCES} app/source_guest_boundary.cpp app/melee_unlocked.rc app/utf8.manifest)
target_sources(melee_source PRIVATE "${NATIVE_RECORDING_CODES}")
target_include_directories(melee_source PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(melee_source PRIVATE runtime/abi app)
mu_msvc_boundary_dependencies(melee_source)
target_sources(melee_source PRIVATE app/crash_report.cpp app/sim_profiler.cpp app/early_start.cpp app/replay_args.cpp app/cosmetics_cli.cpp app/startup_parse.cpp app/startup_early.cpp app/startup_launch.cpp)   # the pieces split out of main.cpp
target_link_libraries(melee_source PRIVATE runtime dbghelp)
mu_msvc_boundary_test()
# The --p2p-* command line: one mu_net session on the game's command channel, chosen at run time when
# those options are given. Without them nothing of it runs and Slippi play is as before.
target_sources(melee_source PRIVATE app/source_p2p.cpp)
target_link_libraries(melee_source PRIVATE mu_net)
# Fighter plugin approval (app/plugin_gate.h, docs/fighter-plugins.md): only plugins Nucleus signed or
# the player approved reach the game library. MELEE_PLUGIN_TEST_KEY trusts the TEST-ONLY key
# (tests/plugin_test_key) for scripted runs; --print-info reports it and windows-build/client_release.py
# refuses to package such a build.
option(MELEE_PLUGIN_TEST_KEY "Trust the TEST-ONLY fighter plugin signing key (scripted tests only, never a release)" OFF)
target_sources(melee_source PRIVATE app/plugin_gate.cpp app/plugin_keys.cpp)
if(TARGET port_monocypher)
  target_link_libraries(melee_source PRIVATE port_monocypher)
endif()
if(MELEE_PLUGIN_TEST_KEY)
  set_source_files_properties(app/plugin_keys.cpp PROPERTIES COMPILE_DEFINITIONS MELEE_PLUGIN_TEST_KEY)
endif()
if(TARGET port_monocypher AND MSVC)
  add_executable(port_plugin_gate_test tests/plugin_gate_test.cpp app/plugin_gate.cpp app/plugin_keys.cpp)
  target_include_directories(port_plugin_gate_test PRIVATE app third_party)
  target_link_libraries(port_plugin_gate_test PRIVATE runtime port_monocypher)
  target_compile_features(port_plugin_gate_test PRIVATE cxx_std_17)
  target_compile_options(port_plugin_gate_test PRIVATE /EHsc)
  target_compile_definitions(port_plugin_gate_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS
    MELEE_PLUGIN_TEST_SEED="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_test_key/TEST_ONLY_ed25519_seed.txt")
  add_test(NAME port_plugin_gate COMMAND port_plugin_gate_test)
endif()
# The command line and --print-info of the gate, through the built program (no disc, no game library).
add_test(NAME source_plugin_approval COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_approval_test.py"
  $<TARGET_FILE:melee_source>)
set_tests_properties(source_plugin_approval PROPERTIES TIMEOUT 300)
# The link map: which runtime objects the program links, and its symbols (tools/crash_triage.py).
target_link_options(melee_source PRIVATE /MAP:$<TARGET_FILE_DIR:melee_source>/melee_source.map)
option(MU_HOST_LINK_AUDIT "Report discarded host COMDATs" OFF)
if(MU_HOST_LINK_AUDIT)
  foreach(target IN ITEMS melee_source runtime runtime_legacy_mods mu_net native_animation port_user_data)
    if(TARGET ${target})
      target_compile_options(${target} PRIVATE /Gy)
    endif()
  endforeach()
  target_link_options(melee_source PRIVATE /OPT:REF /VERBOSE:REF)
  set(link_audit_stamp "${CMAKE_BINARY_DIR}/link-audit.stamp")
  if(NOT EXISTS "${link_audit_stamp}")
    file(TOUCH "${link_audit_stamp}")
  endif()
  set_property(TARGET melee_source APPEND PROPERTY LINK_DEPENDS "${link_audit_stamp}")
endif()
option(MU_HOST_GAME_COVERAGE "Flush an instrumented game DLL at test exit" OFF)
if(MU_HOST_GAME_COVERAGE)
  target_compile_definitions(melee_source PRIVATE MU_HOST_GAME_COVERAGE)
endif()
target_compile_options(melee_source PRIVATE /EHsc)
target_compile_definitions(melee_source PRIVATE MELEE_SOURCE_PORT NOMINMAX _CRT_SECURE_NO_WARNINGS
  MELEE_PORT_VERSION="${MELEE_PORT_VERSION}" MELEE_CPU_BASELINE_NAME="${MELEE_CPU_BASELINE}"
  MELEE_VERSION_COMMAS=${MELEE_VERSION_COMMAS})
# Off by default; never on for a build that goes to a production listing (tests/agent_test_hook_absent.sh checks it).
add_test(NAME source_card_roundtrip COMMAND melee_source --hidden --no-dialogs --volume 0
  --no-music --log-file "${CMAKE_CURRENT_BINARY_DIR}/source-card-roundtrip.log"
  --user-dir "${CMAKE_CURRENT_BINARY_DIR}/source-card-roundtrip/user"
  --settings-path "${CMAKE_CURRENT_BINARY_DIR}/source-card-roundtrip/settings.ini"
  --card-self-test "${CMAKE_CURRENT_BINARY_DIR}/source-card-roundtrip")
# A replay naming a fighter, stage or costume this game does not have, or recorded with installed
# fighters, is refused before its match (exit 5, one log line, no recording); a retail one still plays.
# Needs MELEE_TEST_ISO and the game library (beside the program or MELEE_GAME_DLL); skipped without them.
add_test(NAME source_replay_refusal COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_refusal_test.py"
  $<TARGET_FILE:melee_source>)
set_tests_properties(source_replay_refusal PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)
# Each MELEE_TEST_CRASH kind (an access violation or a stack overflow on the game's thread or another,
# a fault in the game's own code, a library that took the unhandled-exception filter, an unhandled
# C++ exception) leaves melee_port_crash.txt with its stack lines and a minidump, and ends with its own
# code; a crash in a match also leaves the match's replay. Needs MELEE_TEST_ISO and the game library;
# skipped without them or in a public build.
add_test(NAME source_crash_report COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/crash_report_test.py"
  $<TARGET_FILE:melee_source>)
set_tests_properties(source_crash_report PROPERTIES TIMEOUT 900 SKIP_RETURN_CODE 77)
# One scripted offline match played twice with a fixed clock and seed: both state digests must be the
# same, and the same as the one recorded in the test (a change to gameplay updates it on purpose).
add_test(NAME source_match_digest COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/match_digest_test.py"
  $<TARGET_FILE:melee_source>)
set_tests_properties(source_match_digest PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)
add_test(NAME source_widescreen_digest COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/widescreen_digest_test.py" "$<TARGET_FILE:melee_source>")
set_tests_properties(source_widescreen_digest PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77)
add_test(NAME source_widescreen_scenes COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/widescreen_scenes_test.py" "$<TARGET_FILE:melee_source>")
set_tests_properties(source_widescreen_scenes PROPERTIES TIMEOUT 900 SKIP_RETURN_CODE 77)
include(tests/vulkan_cold_start.cmake)
set(agent_user_dir_options --explicit-user-dir)
if(NOT MU_MUSIC_PACKS)
  list(APPEND agent_user_dir_options --no-music-packs)
endif()
add_test(NAME source_agent_user_dir COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/agent_user_dir_test.py" $<TARGET_FILE:melee_source> ${agent_user_dir_options})
set_tests_properties(source_agent_user_dir PROPERTIES TIMEOUT 140 SKIP_RETURN_CODE 77)
foreach(case junction gecko replay plugins cleanup)
  add_test(NAME source_agent_path_${case} COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/agent_path_guard_test.py" $<TARGET_FILE:melee_source> ${case})
  set_tests_properties(source_agent_path_${case} PROPERTIES TIMEOUT 45)
endforeach()
set_tests_properties(source_agent_path_gecko PROPERTIES SKIP_RETURN_CODE 77)
# Two instances with different local input delays play on loopback (tools/p2p_pair.py): 0 mismatched.
# Ports: MU_TEST_BASE_PORT (tools/run_tests.py sets it from the worktree's own range).
add_test(NAME source_p2p_pair COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p_pair_test.py"
  $<TARGET_FILE:melee_source> --different-delays)
set_tests_properties(source_p2p_pair PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77)
add_test(NAME source_p2p_pair_delayed COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/p2p_pair_test.py" $<TARGET_FILE:melee_source> --delayed)
set_tests_properties(source_p2p_pair_delayed PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
mu_add_startup_probe()
mu_add_client_probe(effect_catalog_probe tools/effect_catalog_probe.cpp)
include(tests/source_game.cmake)
if(NOT NUCLEUS_PUBLIC_BUILD)
  add_test(NAME source_rotation_room_http COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/rotation_room_test.py" $<TARGET_FILE:melee_source> --http)
  add_test(NAME source_rotation_three_http COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/rotation_room_test.py" $<TARGET_FILE:melee_source> --http --three)
  set_tests_properties(source_rotation_room_http source_rotation_three_http PROPERTIES LABELS game TIMEOUT 330 SKIP_RETURN_CODE 77)
  add_test(NAME source_rotation_room COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/rotation_room_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_rotation_room PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
  add_test(NAME source_rotation_three COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/rotation_room_test.py" $<TARGET_FILE:melee_source> --three)
  set_tests_properties(source_rotation_three PROPERTIES LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
  add_test(NAME source_chat_pair COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/slippi_chat_pair_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_chat_pair PROPERTIES LABELS game TIMEOUT 270 SKIP_RETURN_CODE 77)
  add_test(NAME source_training_connected COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/training_connected_pair_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_training_connected PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
  add_test(NAME source_offline_form COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/offline_form_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_offline_form PROPERTIES LABELS game TIMEOUT 500 SKIP_RETURN_CODE 77)
  add_test(NAME source_project_costumes_direct COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/project_costumes_direct_test.py" $<TARGET_FILE:melee_source>)
  set_tests_properties(source_project_costumes_direct PROPERTIES LABELS game TIMEOUT 240 SKIP_RETURN_CODE 77)
endif()
mu_game_abi_sources("${PROJECT_SOURCE_DIR}" app/source_host_boot.cpp)
add_executable(port_room_search_test tests/room_search_test.cpp runtime/hle/slippi_rooms.cpp)
target_include_directories(port_room_search_test PRIVATE runtime/abi runtime/hle runtime/host third_party)
target_compile_features(port_room_search_test PRIVATE cxx_std_17)
target_compile_options(port_room_search_test PRIVATE /EHsc)
target_compile_definitions(port_room_search_test PRIVATE NOMINMAX MELEE_PORT_VERSION="${MELEE_PORT_VERSION}")
add_test(NAME port_room_search COMMAND port_room_search_test)
set_tests_properties(port_room_search PROPERTIES ENVIRONMENT "MELEE_AGENT_COPY=1" TIMEOUT 20)

# Slippi's matchmaking service client (hle/slippi_mm_service.cpp, in runtime through the glob above):
# the join message, STUN, the NAT type, and whole sessions against a fake service on loopback.
add_executable(port_slippi_mm_service_test tests/slippi_mm_service_test.cpp runtime/hle/slippi_mm_service.cpp)
target_include_directories(port_slippi_mm_service_test PRIVATE runtime/hle runtime/host third_party)
target_compile_features(port_slippi_mm_service_test PRIVATE cxx_std_17)
target_compile_options(port_slippi_mm_service_test PRIVATE /EHsc)
target_compile_definitions(port_slippi_mm_service_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_slippi_mm_service_test PRIVATE ws2_32 secur32)
mu_built_test(port_slippi_mm_service port_slippi_mm_service_test)
set_tests_properties(port_slippi_mm_service PROPERTIES TIMEOUT 90)
add_executable(port_gpu_resource_test tests/gpu_resource_test.cpp runtime/gx/gx_d3d12.cpp runtime/gx/gx_shader.cpp runtime/gx/gx_texture.cpp runtime/gx/flicker_scan.cpp runtime/gx/texture_replacements.cpp
  runtime/gx/rtx_semantics.cpp)
target_include_directories(port_gpu_resource_test PRIVATE runtime/gx runtime/host runtime/ppc runtime/hle third_party)
target_compile_features(port_gpu_resource_test PRIVATE cxx_std_17)
target_compile_definitions(port_gpu_resource_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS GX_SRV_HEAP_SIZE=32 GX_SAMPLER_HEAP_SIZE=16 GX_CONSTANT_PAGE_SIZE=4096)
target_link_libraries(port_gpu_resource_test PRIVATE d3d12 dxgi d3dcompiler user32)
add_test(NAME port_gpu_resources COMMAND port_gpu_resource_test)
set_tests_properties(port_gpu_resources PROPERTIES TIMEOUT 60)
# Draw-input round trip (no GPU) and the same frame submitted to Direct3D 11 and 12 on WARP.
add_executable(port_frame_record_test tests/frame_record_test.cpp runtime/gx/frame_record.cpp)
target_include_directories(port_frame_record_test PRIVATE runtime/gx runtime/host runtime/ppc runtime/hle runtime/abi third_party)
target_compile_features(port_frame_record_test PRIVATE cxx_std_17)
target_compile_options(port_frame_record_test PRIVATE /EHsc)
target_compile_definitions(port_frame_record_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
add_test(NAME port_frame_record COMMAND port_frame_record_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/frame_record_golden.mfr1")
set(FRAME_REPLAY_COMMON tests/frame_replay_main.cpp runtime/gx/frame_record.cpp runtime/gx/gx_shader.cpp
  runtime/gx/gx_texture.cpp runtime/gx/flicker_scan.cpp runtime/gx/texture_replacements.cpp)
add_executable(port_frame_replay_d3d12 ${FRAME_REPLAY_COMMON} runtime/gx/gx_d3d12.cpp
  runtime/gx/rtx_semantics.cpp)
add_executable(port_frame_replay_d3d11 ${FRAME_REPLAY_COMMON} runtime/gx/gx_d3d11.cpp)
foreach(replay_target port_frame_replay_d3d12 port_frame_replay_d3d11)
  target_include_directories(${replay_target} PRIVATE runtime/gx runtime/host runtime/ppc runtime/hle runtime/abi third_party)
  target_compile_features(${replay_target} PRIVATE cxx_std_17)
  target_compile_options(${replay_target} PRIVATE /EHsc)
  target_compile_definitions(${replay_target} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endforeach()
target_compile_definitions(port_frame_replay_d3d12 PRIVATE FRAME_REPLAY_D3D12)
target_compile_definitions(port_frame_replay_d3d11 PRIVATE FRAME_REPLAY_D3D11)
target_link_libraries(port_frame_replay_d3d12 PRIVATE d3d12 dxgi d3dcompiler user32)
target_link_libraries(port_frame_replay_d3d11 PRIVATE d3d11 dxgi d3dcompiler user32)
add_test(NAME port_frame_replay COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/frame_replay_test.py"
  --record "$<TARGET_FILE:port_frame_record_test>"
  --d3d11 "$<TARGET_FILE:port_frame_replay_d3d11>"
  --d3d12 "$<TARGET_FILE:port_frame_replay_d3d12>")
set_tests_properties(port_frame_replay PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
add_executable(port_texture_source_fixture tests/texture_source_fixture.cpp
  runtime/gx/gx_texture.cpp runtime/gx/texture_replacements.cpp)
if(MU_TEXTURE_PACKS)
  target_sources(port_texture_source_fixture PRIVATE mods/texture_packs.cpp)
endif()
target_compile_definitions(port_texture_source_fixture PRIVATE MU_TEXTURE_PACKS=$<BOOL:${MU_TEXTURE_PACKS}>)
target_include_directories(port_texture_source_fixture PRIVATE runtime/gx runtime/host third_party)
target_compile_features(port_texture_source_fixture PRIVATE cxx_std_17)
target_compile_options(port_texture_source_fixture PRIVATE /EHsc)
target_compile_definitions(port_texture_source_fixture PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_texture_source_fixture PRIVATE shell32)
add_test(NAME port_texture_source COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/texture_source_test.py" "$<TARGET_FILE:port_texture_source_fixture>")
set_tests_properties(port_texture_source PROPERTIES TIMEOUT 30)

# Cache identity follows shader generation, constant layout and pipeline setup.
include(runtime/gx/vulkan_cache.cmake)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  runtime/gx/gx_shader.cpp runtime/gx/gx_shader.h runtime/gx/gx_d3d12.cpp)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx/gx_shader.cpp" GX_SHADER_HASH)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx/gx_shader.h" GX_LAYOUT_HASH)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx/gx_d3d12.cpp" GX_PIPELINE_HASH)
string(SHA256 GX_CACHE_HASH "${GX_SHADER_HASH}${GX_LAYOUT_HASH}${GX_PIPELINE_HASH}")
foreach(cache_target runtime port_gpu_resource_test port_frame_replay_d3d12 port_frame_replay_d3d11)
  target_compile_definitions(${cache_target} PRIVATE GX_SHADER_CACHE_VERSION="${GX_CACHE_HASH}")
endforeach()

add_library(port_imgui STATIC
  third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_dx12.cpp third_party/imgui/backends/imgui_impl_win32.cpp
  third_party/imgui/backends/imgui_impl_vulkan.cpp)
# The Vulkan renderer (gx_vulkan.cpp) opens the loader at run time: headers only, no import library.
target_include_directories(port_imgui PUBLIC third_party/imgui third_party/vulkan-headers/include)
target_compile_definitions(port_imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
target_compile_features(port_imgui PUBLIC cxx_std_17)
target_compile_definitions(port_imgui PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
target_compile_options(port_imgui PRIVATE ${MELEE_ARCH_FLAG})
target_link_libraries(port_imgui PUBLIC d3d12 dxgi d3dcompiler dwmapi)
target_compile_definitions(runtime PRIVATE GX_PC_SETTINGS)
target_link_libraries(runtime PUBLIC port_imgui)
foreach(dll dxc/bin/dxcompiler.dll dxc/bin/dxil.dll)
  set(path "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${dll}")
  if(EXISTS "${path}")
    foreach(host_exe IN LISTS melee_host_exes)
      add_custom_command(TARGET ${host_exe} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${path}" "$<TARGET_FILE_DIR:${host_exe}>")
    endforeach()
  endif()
endforeach()


add_executable(port_read_retry_test tests/read_retry_test.cpp app/source_guest_boundary.cpp)
target_link_libraries(port_read_retry_test PRIVATE runtime)
target_include_directories(port_read_retry_test PRIVATE runtime ../sourceport/game/include)
target_compile_options(port_read_retry_test PRIVATE /EHsc)
target_compile_definitions(port_read_retry_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
add_test(NAME port_read_retry COMMAND port_read_retry_test)

# These Windows fixtures use the same sources, flags and include paths. Keep the
# instrumented and strict-online variants on their own compilation settings.
add_library(port_cosmetic_test_objects OBJECT EXCLUDE_FROM_ALL
  ${MU_COSMETIC_SOURCES} runtime/host/archive_unpack.cpp runtime/host/http_client.cpp)
target_include_directories(port_cosmetic_test_objects PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_cosmetic_test_objects PRIVATE cxx_std_17)
target_compile_options(port_cosmetic_test_objects PRIVATE /EHsc /utf-8)
target_compile_definitions(port_cosmetic_test_objects PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)

include(tests/portable.cmake)
