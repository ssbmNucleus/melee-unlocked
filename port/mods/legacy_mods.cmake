option(MU_MENU_ARCHIVES "Build the installed menu archive category" ON)
option(MU_NEW_STAGES "Build the installed stage category and provider" ON)
option(MU_MUSIC_PACKS "Build the optional local music pack provider" ON)
option(MU_TEXTURE_PACKS "Build the optional local texture pack provider" ON)
option(MU_STAGE_SKINS "Build the installed stage skin provider" ON)
set(MU_STAGE_SKIN_SWITCH "$<$<NOT:$<BOOL:${MU_STAGE_SKINS}>>:MU_STAGE_SKINS_DISABLED>")
get_filename_component(MU_MOD_PORT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(MU_LEGACY_MOD_SOURCES
  mods_menu.cpp mods_menu_cards.cpp mods_menu_categories.cpp mods_menu_characters.cpp
  mods_menu_effects.cpp mods_menu_effect_slots.cpp mods_menu_fetch.cpp mods_menu_fighters.cpp
  mods_menu_install.cpp mods_menu_list.cpp mods_menu_parts.cpp mods_menu_pictures.cpp
  mods_menu_stages.cpp mods_menu_text.cpp)
list(TRANSFORM MU_LEGACY_MOD_SOURCES PREPEND "${MU_MOD_PORT}/runtime/host/")
set(MU_STAGE_POOL_SOURCE "${MU_MOD_PORT}/runtime/host/cosmetic_stage_pools.cpp")
list(APPEND MU_LEGACY_MOD_SOURCES "${MU_STAGE_POOL_SOURCE}")

function(mu_add_legacy_mods runtime)
  set(target "${runtime}_legacy_mods")
  set(legacy_sources ${MU_LEGACY_MOD_SOURCES})
  list(REMOVE_ITEM legacy_sources "${MU_STAGE_POOL_SOURCE}")
  add_library("${target}" OBJECT ${legacy_sources} "${MU_MOD_PORT}/mods/release_scope.cpp")
  if(MU_STAGE_SKINS)
    target_sources("${target}" PRIVATE "${MU_STAGE_POOL_SOURCE}" "${MU_MOD_PORT}/mods/stage_skin_provider.cpp")
  endif()
  target_compile_definitions("${runtime}" PRIVATE "${MU_STAGE_SKIN_SWITCH}")
  if(MU_NEW_STAGES)
    target_sources("${target}" PRIVATE "${MU_MOD_PORT}/mods/new_stages.cpp"
      "${MU_MOD_PORT}/mods/new_stage_provider.cpp" "${MU_MOD_PORT}/mods/new_stage_browser.cpp")
  endif()
  if(MU_MENU_ARCHIVES)
    target_sources("${target}" PRIVATE "${MU_MOD_PORT}/mods/menu_archives.cpp"
      "${MU_MOD_PORT}/mods/menu_archive_provider.cpp" "${MU_MOD_PORT}/mods/menu_archive_browser.cpp"
      "${MU_MOD_PORT}/mods/menu_parts.cpp")
  endif()
  if(MU_TEXTURE_PACKS)
    target_sources("${target}" PRIVATE "${MU_MOD_PORT}/mods/texture_packs.cpp")
  endif()
  if(MU_MUSIC_PACKS)
    target_sources("${target}" PRIVATE "${MU_MOD_PORT}/mods/music_packs.cpp")
  endif()
  target_include_directories("${target}" PRIVATE "${MU_MOD_PORT}/runtime/abi"
    "$<TARGET_PROPERTY:${runtime},INCLUDE_DIRECTORIES>")
  target_compile_definitions("${target}" PRIVATE MU_EXTRA_MOD_CATEGORY=$<BOOL:${MU_MENU_ARCHIVES}> MU_NEW_STAGES=$<BOOL:${MU_NEW_STAGES}>
    "$<TARGET_PROPERTY:${runtime},COMPILE_DEFINITIONS>")
  target_compile_options("${target}" PRIVATE "$<TARGET_PROPERTY:${runtime},COMPILE_OPTIONS>")
  target_compile_features("${target}" PRIVATE cxx_std_17)
  target_sources("${runtime}" PRIVATE $<TARGET_OBJECTS:${target}>)
endfunction()

set_property(SOURCE "${MU_MOD_PORT}/mods/release_scope.cpp" "${MU_MOD_PORT}/app/mod_content_wiring.cpp"
  APPEND PROPERTY COMPILE_DEFINITIONS "MU_EXTRA_MOD_CATEGORY=$<BOOL:${MU_MENU_ARCHIVES}>;MU_NEW_STAGES=$<BOOL:${MU_NEW_STAGES}>")
set_property(SOURCE "${MU_MOD_PORT}/app/mod_content_wiring.cpp"
  "${MU_MOD_PORT}/runtime/gx/settings_interface.cpp" "${MU_MOD_PORT}/runtime/gx/settings_page_audio.cpp"
  APPEND PROPERTY COMPILE_DEFINITIONS "MU_MUSIC_PACKS=$<BOOL:${MU_MUSIC_PACKS}>")
set_property(SOURCE "${MU_MOD_PORT}/app/source_host_boot.cpp" APPEND PROPERTY COMPILE_DEFINITIONS "MU_NEW_STAGES=$<BOOL:${MU_NEW_STAGES}>")
set_property(SOURCE "${MU_MOD_PORT}/app/mod_content_wiring.cpp" "${MU_MOD_PORT}/app/main.cpp"
  "${MU_MOD_PORT}/app/startup_parse.cpp"
  "${MU_MOD_PORT}/runtime/gx/settings_interface.cpp" "${MU_MOD_PORT}/runtime/gx/settings_page_video.cpp"
  APPEND PROPERTY COMPILE_DEFINITIONS "MU_TEXTURE_PACKS=$<BOOL:${MU_TEXTURE_PACKS}>")

set_property(SOURCE "${MU_MOD_PORT}/app/mod_content_wiring.cpp"
  APPEND PROPERTY COMPILE_DEFINITIONS "${MU_STAGE_SKIN_SWITCH}")
