// New Stages provider. SPDX-License-Identifier: GPL-2.0-or-later
#include "../runtime/abi/mu_stage_select_wire.gen.h"
#include "new_stage_provider.h"
#include "new_stages.h"
#include "mods_menu.h"
#include "release_scope.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>

namespace host::new_stages {
namespace {
const MuContentServices* services;
Context context;
enum Status : uint8_t { Available, Checking, CopyNeeded, Unsupported, SeatLeft, FileUnavailable };
struct ListedStage {
  std::string id, base, name;
  MuStageIdentity online_file{};
  uint8_t status = Available;
};
std::vector<ListedStage> listed;
bool listed_online = false;
std::map<std::string, std::vector<uint8_t>> icons;

struct LoadedStage {
  Installed info;
  std::vector<uint8_t> bytes;
};
LoadedStage offline_stage;

bool same_file(const MuStageIdentity& a, const MuStageIdentity& b) {
  return a.base_kind == b.base_kind && std::memcmp(a.sha256, b.sha256, sizeof a.sha256) == 0;
}

MuStageIdentity identity(const Installed& info, const Digest& digest) {
  MuStageIdentity result{};
  result.base_kind = stage_kind(info.base);
  std::copy(digest.begin(), digest.end(), result.sha256);
  auto name = host::mods_menu::drawable(info.name, sizeof result.name - 1);
  if (name.empty()) name = "New Stage";
  std::memcpy(result.name, name.data(), name.size());
  return result;
}

int32_t enabled(void*, uint32_t source, uint32_t flags, int32_t online_mode) {
  if (flags & (MU_CONTENT_VANILLA_ONLY | MU_CONTENT_VANILLA_GAME)) return 0;
  if (source == MU_MATCH_REPLAY) return 1;
  if (flags & (MU_CONTENT_REPLAY | MU_CONTENT_P2P)) return 0;
  if (source == MU_MATCH_PEER)
    return (online_mode == context.direct || online_mode == context.teams) &&
           release_scope::on(release_scope::kNewStages);
  return online_mode < 0 && !(flags & MU_CONTENT_ONLINE_ACTIVE) &&
         release_scope::gate(release_scope::kNewStages, "added stages are not on the stage select");
}

bool offline_enabled() {
  return enabled(nullptr, MU_MATCH_LOCAL, context.flags(), context.mode());
}

bool online_enabled() {
  return context.online.refresh_choices && enabled(nullptr, MU_MATCH_PEER, context.flags(), context.mode());
}

bool load_stage(const Installed& info, LoadedStage* out) {
  uint32_t size = 0;
  if (services->read_mounted(services->ctx, info.base.c_str(), nullptr, 0, &size) != MU_CONTENT_OK ||
      !size || size > 64u * 1024 * 1024) return false;
  std::vector<uint8_t> retail(size);
  return services->read_mounted(services->ctx, info.base.c_str(), retail.data(), size, &size) == MU_CONTENT_OK &&
         served(info.id, retail, &out->bytes, &out->info, info.base);
}

uint8_t offline_status(const ListedStage& stage, bool pick) {
  Installed info;
  if (!offline_enabled() || !find(stage.id, &info) || info.base != stage.base) return FileUnavailable;
  if (pick) {
    LoadedStage candidate;
    if (!load_stage(info, &candidate)) return FileUnavailable;
    offline_stage = std::move(candidate);
    services->log_line(services->ctx, ("new stages: " + info.id + " \"" + stage.name +
        "\" picked for the next match on " + info.base).c_str());
    return Available;
  }
  Digest digest;
  return installed_digest(info, &digest) ? Available : FileUnavailable;
}

int32_t stage_base(void*, const char* path, uint8_t kind, MuStageBase* out) {
  if (path) kind = stage_kind(path[0] == '/' ? path + 1 : path);
  const char* base = base_file(kind);
  if (!base) return MU_CONTENT_MISSING;
  *out = {};
  out->kind = kind;
  std::memcpy(out->path, base, std::strlen(base));
  return MU_CONTENT_OK;
}

uint32_t list_stages(void*, MuStageIdentity* out, uint32_t capacity) {
  refresh_installations();
  uint32_t count = 0;
  for (const auto& info : list()) {
    if (count == capacity) break;
    Digest digest;
    if (installed_digest(info, &digest)) out[count++] = identity(info, digest);
  }
  return count;
}

int32_t prepare(void*, const MuMatchContentRequest* request, MuMatchStage* out) {
  MuStageBase base{};
  if (stage_base(nullptr, nullptr, static_cast<uint8_t>(request->base_kind), &base) != MU_CONTENT_OK)
    return MU_CONTENT_MISSING;
  LoadedStage candidate;
  Digest digest;
  if (request->source == MU_MATCH_LOCAL) {
    if (offline_stage.info.base != base.path) {
      offline_stage = {};
      return MU_CONTENT_MISSING;
    }
    candidate = std::move(offline_stage);
    offline_stage = {};
    if (!parse_digest(candidate.info.sha256, &digest)) return MU_CONTENT_INVALID;
  } else {
    refresh_installations();
    for (const auto& info : list()) {
      if (info.base != base.path) continue;
      Digest installed;
      if (!installed_digest(info, &installed) || !same_file(identity(info, installed), request->required_stage))
        continue;
      if (load_stage(info, &candidate) && parse_digest(candidate.info.sha256, &digest) &&
          same_file(identity(candidate.info, digest), request->required_stage)) break;
      candidate = {};
    }
    if (candidate.bytes.empty()) return MU_CONTENT_MISSING;
  }
  auto* lease = new LoadedStage(std::move(candidate));
  *out = {identity(lease->info, digest), base, lease->bytes.data(), static_cast<uint32_t>(lease->bytes.size()),
          lease, [](void* value) { delete static_cast<LoadedStage*>(value); }};
  return MU_CONTENT_OK;
}

void clear_selection(void*) { offline_stage = {}; }

void stage_select(const uint8_t* p, size_t n, std::vector<uint8_t>& reply) {
  reply = {0};
  const auto op = muw_stage_select_tx_op(p);
  if (op == MUW_STAGE_SELECT_OP_LIST && n == MUW_STAGE_SELECT_LIST_TX_SIZE) {
    const bool online = muw_stage_select_list_tx_online(p) != 0;
    const size_t first = muw_stage_select_list_tx_first(p);
    if (online ? !online_enabled() : !offline_enabled()) return;
    if (first == 0) {
      listed.clear();
      icons.clear();
      listed_online = online;
      refresh_installations();
      const auto all = list();
      if (online) {
        MuStageChoice choices[4 * kMaxInstalled]{};
        const auto count = context.online.refresh_choices(context.online.ctx, choices, 4 * kMaxInstalled);
        for (uint32_t i = 0; i < count; ++i) {
          const auto& choice = choices[i];
          const char* base = base_file(choice.stage.base_kind);
          if (!base) continue;
          const auto found = std::find_if(all.begin(), all.end(), [&](const Installed& info) {
            Digest digest;
            if (info.base != base) return false;
            const bool valid = info.sha256.empty() ? installed_digest(info, &digest) : parse_digest(info.sha256, &digest);
            return valid && same_file(identity(info, digest), choice.stage);
          });
          listed.push_back({found == all.end() ? std::string() : found->id, base,
                            host::mods_menu::drawable(choice.stage.name, 39), choice.stage, choice.status});
        }
        for (const auto& info : all) {
          if (std::none_of(listed.begin(), listed.end(), [&](const auto& item) { return item.id == info.id; }))
            listed.push_back({info.id, info.base, host::mods_menu::drawable(info.name, 39), {}, CopyNeeded});
        }
      } else {
        for (const auto& info : all) listed.push_back({info.id, info.base, host::mods_menu::drawable(info.name, 39)});
      }
      if (!listed.empty()) {
        const auto available = std::count_if(listed.begin(), listed.end(), [](const auto& entry) { return entry.status == Available; });
        const auto message = std::string("new stages: the ") + (online ? "online" : "Versus") +
            " stage select lists " + std::to_string(listed.size()) + " (" + std::to_string(available) + " available)";
        services->log_line(services->ctx, message.c_str());
      }
    }
    const size_t total = std::min<size_t>(listed.size(), 4 * kMaxInstalled);
    const size_t count = first < total ? std::min<size_t>(total - first, MUW_STAGE_SELECT_LIST_RX_ROWS_COUNT) : 0;
    reply.assign(MUW_STAGE_SELECT_LIST_RX_MIN_SIZE + count * MUW_STAGE_SELECT_LIST_RX_ROWS_STRIDE, 0);
    auto* out = reply.data();
    muw_stage_select_list_rx_set_ok(out, 1);
    muw_stage_select_list_rx_set_total(out, total);
    muw_stage_select_list_rx_set_random(out, random_included());
    for (size_t i = 0; i < count; ++i) {
      const auto& entry = listed[first + i];
      muw_stage_select_list_rx_set_rows_stage_kind(out, i, stage_kind(entry.base));
      muw_stage_select_list_rx_set_rows_status(out, i, entry.status);
      std::memcpy(muw_stage_select_list_rx_rows_name_mut(out, i), entry.name.data(),
                  std::min<size_t>(entry.name.size(), MUW_STAGE_SELECT_LIST_RX_ROWS_NAME_BYTES));
    }
    return;
  }
  if (op == MUW_STAGE_SELECT_OP_RANDOM && n == MUW_STAGE_SELECT_RANDOM_TX_SIZE) {
    const auto enabled = muw_stage_select_random_tx_enabled(p);
    if (enabled <= 1 && (offline_enabled() || online_enabled()) && set_random_included(enabled != 0)) {
      reply.assign(MUW_STAGE_SELECT_RANDOM_RX_SIZE, 0);
      muw_stage_select_random_rx_set_ok(reply.data(), 1);
      muw_stage_select_random_rx_set_enabled(reply.data(), enabled);
    }
    return;
  }
  if (op == MUW_STAGE_SELECT_OP_STATUS && n == MUW_STAGE_SELECT_STATUS_TX_SIZE) {
    if (listed_online) context.online.refresh_choices(context.online.ctx, nullptr, 0);
    else refresh_installations();
    reply.assign(MUW_STAGE_SELECT_STATUS_RX_MIN_SIZE + listed.size(), 0);
    muw_stage_select_status_rx_set_ok(reply.data(), 1);
    for (size_t i = 0; i < listed.size(); ++i) {
      const auto& entry = listed[i];
      const auto status = listed_online ? context.online.status(context.online.ctx, &entry.online_file)
                                        : offline_status(entry, false);
      muw_stage_select_status_rx_set_entries(reply.data(), i, status);
    }
    return;
  }
  if (op == MUW_STAGE_SELECT_OP_ICON && n == MUW_STAGE_SELECT_ICON_TX_SIZE) {
    const auto index = muw_stage_select_icon_tx_index(p);
    if (index >= listed.size()) return;
    const std::string& id = listed[index].id;
    auto it = icons.find(id);
    if (it == icons.end()) it = icons.emplace(id, icon(id)).first;
    const auto& px = it->second;
    const size_t at = muw_stage_select_icon_tx_offset(p);
    if (at >= px.size()) return;
    const size_t size = px.size(), part = std::min<size_t>(size - at, 3840);
    reply.assign(MUW_STAGE_SELECT_ICON_RX_SIZE, 0);
    auto* out = reply.data();
    muw_stage_select_icon_rx_set_ok(out, 1);
    muw_stage_select_icon_rx_set_width(out, kIconWidth);
    muw_stage_select_icon_rx_set_height(out, kIconHeight);
    muw_stage_select_icon_rx_set_bytes(out, size);
    reply.insert(reply.end(), px.begin() + static_cast<std::ptrdiff_t>(at),
                 px.begin() + static_cast<std::ptrdiff_t>(at + part));
    return;
  }
  if (op == MUW_STAGE_SELECT_OP_PICK && n == MUW_STAGE_SELECT_PICK_TX_SIZE) {
    const auto index = muw_stage_select_pick_tx_index(p);
    uint16_t token = 0;
    if (index == 0xFF) {
      clear_selection(nullptr);
    } else {
      if (index >= listed.size()) return;
      const auto& entry = listed[index];
      uint8_t status;
      if (listed_online) {
        context.online.refresh_choices(context.online.ctx, nullptr, 0);
        status = context.online.pick(context.online.ctx, &entry.online_file, &token);
      } else {
        refresh_installations();
        status = offline_status(entry, true);
      }
      if (status != Available) {
        reply.assign(MUW_STAGE_SELECT_PICK_REFUSED_RX_SIZE, 0);
        muw_stage_select_pick_refused_rx_set_status(reply.data(), status);
        return;
      }
    }
    reply.assign(MUW_STAGE_SELECT_PICK_RX_SIZE, 0);
    muw_stage_select_pick_rx_set_ok(reply.data(), 1);
    muw_stage_select_pick_rx_set_token(reply.data(), token);
  }
}

int32_t command(void*, const uint8_t* in, uint32_t size, uint8_t* out, uint32_t capacity, uint32_t* used) {
  std::vector<uint8_t> reply;
  stage_select(in, size, reply);
  if (reply.size() > capacity) return MU_CONTENT_BUFFER_TOO_SMALL;
  std::copy(reply.begin(), reply.end(), out);
  *used = static_cast<uint32_t>(reply.size());
  return MU_CONTENT_OK;
}
}  // namespace

MuMatchContentProvider provider(const MuContentServices* svc, const Context& inputs) {
  services = svc;
  context = inputs;
  return {nullptr, enabled, list_stages, stage_base, prepare, clear_selection, command};
}
}  // namespace host::new_stages
