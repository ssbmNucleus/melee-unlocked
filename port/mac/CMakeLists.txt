# Apple Clang builds the host. GCC builds the game in the fixed-layout ELF format
# consumed by the Mac loader, with the same big-endian disc structures as Linux.
cmake_minimum_required(VERSION 3.25)
enable_language(OBJCXX)
include(ExternalProject)

set(game_build "${PROJECT_BINARY_DIR}/game")
ExternalProject_Add(melee_game
  SOURCE_DIR "${PROJECT_SOURCE_DIR}/sourceport/game"
  BINARY_DIR "${game_build}"
  CMAKE_ARGS
    "-DCMAKE_TOOLCHAIN_FILE=${PROJECT_SOURCE_DIR}/sourceport/cmake/mac-arm64-game.cmake"
    "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
    "-DNUCLEUS_PUBLIC_BUILD=${NUCLEUS_PUBLIC_BUILD}"
    "-DMU_MENU_ARCHIVES=${MU_MENU_ARCHIVES}"
    "-DMU_NEW_STAGES=${MU_NEW_STAGES}"
    "-DPython3_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>"
  BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target melee_game --parallel 3
  BUILD_ALWAYS TRUE
  BUILD_BYPRODUCTS "${game_build}/melee_game.so" "${game_build}/melee_game.snapexcl"
  INSTALL_COMMAND "")

add_subdirectory(../linux/full full)
target_compile_definitions(full_runtime PUBLIC MU_NATIVE_MAC_ARM64)
target_compile_definitions(melee_source PRIVATE MU_NATIVE_MAC_ARM64)

# Load MoltenVK only when Vulkan is requested. Keep the development layout the same as the app's.
set(moltenvk_version v1.4.2)
set(moltenvk_sha f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e)
set(MELEE_MOLTENVK_ARCHIVE "" CACHE FILEPATH "Local copy of the pinned MoltenVK release archive")
set(moltenvk_archive "${MELEE_MOLTENVK_ARCHIVE}")
if(NOT moltenvk_archive)
  set(moltenvk_archive "${PROJECT_BINARY_DIR}/MoltenVK-${moltenvk_version}-macos.tar")
  file(DOWNLOAD "https://github.com/KhronosGroup/MoltenVK/releases/download/${moltenvk_version}/MoltenVK-macos.tar"
    "${moltenvk_archive}" EXPECTED_HASH "SHA256=${moltenvk_sha}" TIMEOUT 300 TLS_VERIFY ON)
else()
  get_filename_component(moltenvk_archive "${moltenvk_archive}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
  file(SHA256 "${moltenvk_archive}" archive_sha)
  if(NOT archive_sha STREQUAL moltenvk_sha)
    message(FATAL_ERROR "MoltenVK ${moltenvk_version}: SHA-256 mismatch for ${moltenvk_archive}")
  endif()
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${moltenvk_archive}")
set(moltenvk_dylib "MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib")
set(moltenvk_framework "${CMAKE_CURRENT_BINARY_DIR}/Frameworks/libMoltenVK.dylib")
add_custom_command(OUTPUT "${moltenvk_framework}" "${CMAKE_CURRENT_BINARY_DIR}/MoltenVK/LICENSE"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Frameworks"
  COMMAND "${CMAKE_COMMAND}" -E tar xf "${moltenvk_archive}" -- "${moltenvk_dylib}" MoltenVK/LICENSE
  COMMAND /usr/bin/lipo "${moltenvk_dylib}" -thin arm64 -output "${moltenvk_framework}"
  COMMAND "${CMAKE_COMMAND}" -E touch "${CMAKE_CURRENT_BINARY_DIR}/MoltenVK/LICENSE"
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  DEPENDS "${moltenvk_archive}" "${CMAKE_CURRENT_LIST_FILE}"
  VERBATIM)
add_custom_target(mac_moltenvk DEPENDS "${moltenvk_framework}" "${CMAKE_CURRENT_BINARY_DIR}/MoltenVK/LICENSE")
add_dependencies(melee_source mac_moltenvk)

add_executable(port_moltenvk_settings_test moltenvk_settings_test.cpp)
target_include_directories(port_moltenvk_settings_test PRIVATE ../runtime/gx ../third_party/vulkan-headers/include)
target_compile_features(port_moltenvk_settings_test PRIVATE cxx_std_17)
add_dependencies(port_moltenvk_settings_test mac_moltenvk)
add_test(NAME port_moltenvk_settings COMMAND port_moltenvk_settings_test "${moltenvk_framework}")
set_tests_properties(port_moltenvk_settings PROPERTIES LABELS quick TIMEOUT 30)

add_custom_target(mac_game_files ALL
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${game_build}/melee_game.so" "${game_build}/melee_game.snapexcl" "$<TARGET_FILE_DIR:melee_source>"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory "${game_build}/TM" "$<TARGET_FILE_DIR:melee_source>/TM"
  DEPENDS melee_game
  VERBATIM)
if(NOT MELEE_MAC_HOST_ONLY)
  add_dependencies(melee_source mac_game_files)
endif()

add_executable(mac_shader_seed EXCLUDE_FROM_ALL seed_build.cpp
  ../runtime/gx/gx_shader.cpp ../runtime/gx/gx_texture.cpp)
target_include_directories(mac_shader_seed PRIVATE ../runtime/gx)
target_compile_features(mac_shader_seed PRIVATE cxx_std_17)
