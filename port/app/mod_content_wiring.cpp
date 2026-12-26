// Startup composition for the optional content provider.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mod_content_wiring.h"
#include "source_host_internal.h"
#ifndef MU_STAGE_SKINS_DISABLED
#include "../mods/stage_skin_provider.h"
#endif
#if MU_TEXTURE_PACKS
#include "../mods/texture_packs.h"
#include "texture_replacements.h"
#include "host_log.h"
#endif
#include "mu_content_service.h"
#if MU_MUSIC_PACKS
#include "../mods/music_packs.h"
#include "jukebox.h"
#include "test_env.h"
#include "user_data.h"
#include <windows.h>
#ifdef __APPLE__
#include "slippi_online.h"
#endif
#endif
#if MU_NEW_STAGES
#include "../mods/new_stage_provider.h"
#include "../mods/new_stages.h"
#include "slippi_online.h"
#endif

namespace source_port::host_internal {
bool publish_cosmetic_files(const std::string& slot, const host::cosmetics::RepublishResult& result);
}

#if MU_EXTRA_MOD_CATEGORY
#include "../mods/menu_archives.h"
#include "release_scope.h"
#endif

bool mod_css_background_active() {
#if MU_EXTRA_MOD_CATEGORY
  return host::menu_mods::css_background_active();
#else
  return false;
#endif
}

void configure_mod_content(const std::string& settings_path) {
#ifndef MU_STAGE_SKINS_DISABLED
  namespace host_state = source_port::host_internal;
  host::stage_skins::configure(mu_content_services(), host_state::g_cosmetic_fst,
                               host_state::publish_cosmetic_files);
  const MuStagePresentationProvider presentation{
      [](const char* path) -> int32_t {
        return !host_state::g_replaying && host::stage_skins::prepare(path);
      },
      [](const char* path, int32_t direction) -> int32_t {
        return !host_state::g_replaying && host::stage_skins::cycle(path, direction);
      },
      host::stage_skins::refresh
  };
  mu_content_bind_stage_presentation(&presentation);
#endif
#if MU_EXTRA_MOD_CATEGORY
  const auto* services = mu_content_services();
  host::menu_mods::configure(settings_path, services);
  const auto provider = host::menu_mods::provider(services, [] {
    return host::release_scope::gate(host::menu_mods::kCategory, "installed menu mods are not published");
  });
  mu_content_bind(&provider);
#endif
#if MU_NEW_STAGES
  namespace online = slippi::online;
  const MuStageSelectOnline select{
    nullptr,
    [](void*, MuStageChoice* out, uint32_t capacity) -> uint32_t {
      online::refresh_new_stages();
      if (!capacity) return 0;
      uint32_t count = 0;
      for (const auto& choice : online::new_stage_choices()) {
        if (count == capacity) break;
        out[count++] = {slippi::content_wire::from_wire_stage(choice.stage), choice.status};
      }
      return count;
    },
    [](void*, const MuStageIdentity* stage) -> uint8_t {
      return online::new_stage_status(slippi::content_wire::to_wire_stage(*stage), false);
    },
    [](void*, const MuStageIdentity* stage, uint16_t* token) -> uint8_t {
      const auto status = online::new_stage_status(slippi::content_wire::to_wire_stage(*stage), true);
      if (status == slippi::content_wire::StageChoice::Available) *token = slippi::content_wire::kStageTokenFirst;
      return status;
    }
  };
  host::new_stages::configure(settings_path, mu_content_services());
  const host::new_stages::Context context{
    source_port::host_internal::match_content_flags, source_port::host_internal::match_content_mode, 2, 3, select
  };
  const auto stages = host::new_stages::provider(mu_content_services(), context);
  mu_content_bind_match(&stages);
#endif
  (void)settings_path;
}

void configure_mod_audio() {
#if MU_MUSIC_PACKS
  host::music_packs::configure(mu_content_services(), [](bool allow_relative) -> std::optional<std::filesystem::path> {
    if (host::test_env::agent_copy()) return host::user_data::agent_dir();
#ifdef __APPLE__
    const auto& user = slippi::online::config().user_dir;
    if (user.empty() && !allow_relative) return std::nullopt;
    return std::filesystem::u8path(user);
#else
    wchar_t module[32768];
    const DWORD size = GetModuleFileNameW(nullptr, module, (DWORD)_countof(module));
    if (size && size < _countof(module))
      return std::filesystem::path(std::wstring(module, size)).parent_path();
    if (allow_relative) return std::filesystem::path{};
    return std::nullopt;
#endif
  });
  static const slippi::jukebox::TrackOverrides tracks{
      host::music_packs::resolve_track, host::music_packs::note_stage_songs, host::music_packs::open_folder
  };
  slippi::jukebox::set_track_overrides(&tracks);
#endif
}

void configure_optional_texture_source() {
#if MU_TEXTURE_PACKS
  static const auto source = host::texture_packs::source(host::log);
  gx::texture_replacements::bind_source(&source);
#endif
}

void mount_mod_audio() {
#if MU_MUSIC_PACKS
  host::music_packs::mount();
#endif
}

std::vector<const char*> mod_data_directories() {
  std::vector<const char*> directories;
#if MU_NEW_STAGES
  directories.push_back(host::new_stages::kDataDirectory);
#endif
#if MU_EXTRA_MOD_CATEGORY
  directories.push_back(host::menu_mods::kDataDirectory);
#endif
  return directories;
}
