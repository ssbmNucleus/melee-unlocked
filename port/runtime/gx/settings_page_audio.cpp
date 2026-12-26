// Audio commands and live diagnostics.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "pc_settings_internal.h"

namespace gx {
bool settings_audio_action(const std::string& id, const char* label, SettingsPageContext&) {
#if MU_MUSIC_PACKS
  if (id == "open_music_packs") {
    if (ImGui::Button(label)) slippi::jukebox::open_track_overrides();
    settings_help("See Tracks.txt for the disc track names. For /audio/name.hps, put name.mp3 in MusicPacks/audio.");
    return true;
  }
#endif
  if (id == "audio_latency") {
    if (host::audio_running()) {
      host::AsioStatus asio;
      if (host::audio_asio_info(&asio))
        settings_hint("ASIO %s: %ld samples at %u Hz. Driver latency: %ld samples. Game queue: %u ms.",
                      asio.driver.c_str(), asio.buffer_frames, asio.sample_rate, asio.latency_out, host::audio_target_ms());
      else
        settings_hint("Output latency: %u ms buffer, %u ms device. Output period: %.1f ms.",
                      host::audio_target_ms(), host::audio_device_queue_ms(), host::audio_engine_period_us() / 1000.0f);
    }
  } else if (id == "audio_output_gaps") {
    if (host::audio_running()) {
      uint64_t ms = 0;
      const auto count = host::audio_underruns(&ms);
      settings_hint("Output gaps this session: %llu (%llu ms)", (unsigned long long)count, (unsigned long long)ms);
    }
  } else return false;
  return true;
}
}  // namespace gx
