// Match-content lifecycle at game, peer setup, and replay boundaries.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "mu_content_service.h"

namespace source_port::host_internal {
namespace {
uint64_t next_epoch = 0;
uint64_t pending_epoch = 0;
uint64_t active_epoch = 0;
uint32_t pending_source = MU_MATCH_LOCAL;
MuStageIdentity pending_stage{};

bool same_stage(const MuStageIdentity& a, const MuStageIdentity& b) {
  return a.base_kind == b.base_kind && std::memcmp(a.sha256, b.sha256, sizeof a.sha256) == 0;
}

void cancel_pending() {
  mu_content_end_match(pending_epoch);
  pending_epoch = 0;
}

void publish_match(uint64_t epoch, uint16_t kind, const char* path, uint32_t* changed) {
  if (mu_content_begin_match(epoch, kind, path, changed) != MU_CONTENT_OK) return;
  active_epoch = epoch;
  pending_epoch = 0;
  if (*changed) {
    MuStageIdentity stage{};
    mu_content_match_stage(&stage, nullptr);
    std::string name(path[0] == '/' ? path : std::string("/") + path);
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });
    host::log("match content: %s plays as %s (entry %d)", name.c_str(), stage.name, active_match_entry());
  }
}
}  // namespace

uint32_t match_content_flags() {
  uint32_t flags = named_content_flags(MU_CONTENT_CHANGE_READY);
  if (source_p2p::requested()) flags |= MU_CONTENT_P2P;
  return flags;
}

int match_content_mode() { return slippi::online::session_mode(); }

bool reserve_match_stage(uint32_t source, int mode, uint16_t kind, const MuStageIdentity* stage) {
  if (!stage) {
    if (pending_source == source) cancel_pending();
    return true;
  }
  if (kind != stage->base_kind) {
    cancel_pending();
    return false;
  }
  MuStageIdentity active{};
  if (source == MU_MATCH_PEER && mu_content_match_stage(&active, nullptr) == MU_CONTENT_OK &&
      same_stage(active, *stage)) return true;
  if (!pending_epoch || pending_source != source || !same_stage(pending_stage, *stage)) {
    cancel_pending();
    pending_epoch = ++next_epoch;
    pending_source = source;
    pending_stage = *stage;
  }
  const MuMatchContentRequest request{source, match_content_flags(), mode, kind, *stage};
  if (mu_content_prepare_match(pending_epoch, &request) == MU_CONTENT_OK) return true;
  cancel_pending();
  return false;
}

int32_t match_content_command(const uint8_t* p, uint32_t n, uint8_t* out,
                              uint32_t capacity, uint32_t* used) {
  if (!p || !n || !out || capacity < 4 || !used) return -2;
  *used = 0;
  if (p[0] == MU_MATCH_CONTENT_QUERY && n == 1) {
    const auto entry = static_cast<uint32_t>(active_match_entry());
    for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(entry >> (24 - 8 * i));
    *used = 4;
    return 0;
  }
  if (p[0] == MU_MATCH_CONTENT_END && n == 1) {
    out[0] = static_cast<uint8_t>(mu_content_end_match(active_epoch));
    // The game waits for the stage's outstanding work and removes its cache entry before END.
    mu_content_drain_match(active_epoch);
    active_epoch = 0;
    mu_content_clear_stage_selection();
    *used = 1;
    return 0;
  }
  if (p[0] != MU_MATCH_CONTENT_BEGIN || n < 4 || n > 3 + MU_STAGE_PATH_MAX ||
      std::memchr(p + 3, 0, n - 3)) return -2;
  const uint16_t kind = static_cast<uint16_t>((p[1] << 8) | p[2]);
  const std::string path(reinterpret_cast<const char*>(p + 3), n - 3);
  if (path.size() > MU_NAMED_ARCHIVE_PATH_MAX) {
    // The match alias has a shorter path limit than the local presentation request.
    out[0] = mu_content_prepare_stage_presentation(path.c_str()) != 0;
    *used = 1;
    return 0;
  }
  uint32_t changed = 0;
  if (active_epoch) {
    if (mu_content_begin_match(active_epoch, kind, path.c_str(), &changed) != MU_CONTENT_OK) return -2;
  } else {
    const bool required = pending_epoch != 0;
    if (!required) {
      const MuMatchContentRequest request{MU_MATCH_LOCAL, match_content_flags(),
                                          match_content_mode(), kind, {}};
      const uint64_t epoch = ++next_epoch;
      if (mu_content_prepare_match(epoch, &request) == MU_CONTENT_OK) pending_epoch = epoch;
    }
    if (pending_epoch) {
      publish_match(pending_epoch, kind, path.c_str(), &changed);
      if (!active_epoch) {
        cancel_pending();
        if (required) {
          host::log("match content: the agreed stage does not match the game's preload; the match is not started");
          host::request_exit(host::kReplayRefusedExit);
          return -2;
        }
      }
    }
  }
  // Local presentation may publish several archives. It runs after gameplay content
  // is resolved, so a match-owned stage still wins the file lookup.
  const bool presentation_changed = mu_content_prepare_stage_presentation(path.c_str()) != 0;
  out[0] = changed || presentation_changed;
  *used = 1;
  return 0;
}

void cancel_replay_stage() {
  if (pending_source == MU_MATCH_REPLAY) cancel_pending();
}
}  // namespace source_port::host_internal
