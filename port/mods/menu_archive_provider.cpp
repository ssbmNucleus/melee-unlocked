// Session provider for installed menu art.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "menu_archives.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace host::menu_mods {
namespace {

struct Publication {
  uint64_t generation = UINT64_MAX;
  std::string key;
  bool live = false;
  bool css_background = false;
};

struct Session {
  const MuContentServices* services = nullptr;
  bool (*enabled)() = nullptr;
  bool disabled = false;
  uint64_t drained = 0;
  std::unordered_map<std::string, Publication> publications;

  void withdraw(const std::string& path, Publication& state) {
    services->set_override(services->ctx, path.c_str(), nullptr, 0);
    state.live = false;
  }

  int32_t read_base(const std::string& path, std::vector<uint8_t>* bytes) const {
    uint32_t size = 0;
    const auto read = services->read_presentation_base(services->ctx, path.c_str(), nullptr, 0, &size);
    if (read != MU_CONTENT_OK) return read;
    if (!size || size > kMaxBytes) return MU_CONTENT_INVALID;
    bytes->resize(size);
    return services->read_presentation_base(services->ctx, path.c_str(), bytes->data(), size, &size);
  }

  void update(const std::string& target, const std::string& path) {
    auto& state = publications[path];
    const auto ready = generation();
    if (state.generation == ready) return;
    const auto parts = installed_parts(target);
    const auto candidate = parts.empty() ? candidate_for(target, "") : std::nullopt;
    std::string key = candidate ? candidate->key : "";
    for (const auto& [mod, part] : parts) {
      key += mod.id + "/" + mod.sha256 + (part.bytes.empty() ? "-" : "+");
    }
    state.generation = ready;
    if (state.key == key) return;
    if (key.empty()) {
      if (state.live) log("menu mods: %s is the disc's again", target.c_str());
      withdraw(path, state);
      state.key.clear();
      return;
    }

    std::vector<uint8_t> bytes;
    const bool direct = target != "MnSlChr.usd";
    int32_t read = MU_CONTENT_MISSING;
    if (!parts.empty() && services->read_presentation_base) {
      read = read_base(path, &bytes);
    } else if (services->mounted_owns && services->mounted_owns(services->ctx, path.c_str())) {
      read = read_reference(target, &bytes);
    }
    if (read != MU_CONTENT_OK || bytes.empty()) {
      if (read == MU_CONTENT_IO_ERROR) state.generation = UINT64_MAX;  // retry at the next safe point
      withdraw(path, state);
      state.key.clear();
      return;
    }

    bool modified = candidate && validate(target, *candidate, bytes);
    if (modified) bytes = *candidate->bytes;
    bool css_background = false;
    for (const auto& [mod, part] : parts) {
      std::string error;
      if (part.bytes.empty()) error = "Its saved file is missing or damaged.";
      else if (apply_part(part, &bytes, &error)) {
        modified = true;
        css_background |= part.kind == PartKind::Background;
      }
      report_part(mod, error);
    }
    state.key = std::move(key);
    if (!modified) {
      if (state.live) log("menu mods: %s is the disc's again", target.c_str());
      withdraw(path, state);
      return;
    }
    const auto publish = direct ? services->set_presentation : services->set_override;
    const auto result = publish ? publish(services->ctx, path.c_str(), bytes.data(),
                                         static_cast<uint32_t>(bytes.size())) : MU_CONTENT_INVALID;
    if (result == MU_CONTENT_OK) {
      state.live = true;
      state.css_background = css_background;
    } else if (result == MU_CONTENT_NO_SPACE) {
      log("menu mods: could not load %s: this run's menu mod range is full (restart to serve it)", target.c_str());
      if (!parts.empty()) withdraw(path, state);
      else state.live = false;  // the whole-file path keeps a failed publication blocked
    } else {
      withdraw(path, state);
    }
  }

  static void refresh(void* context, uint32_t event, uint32_t flags, const char* path) {
    auto& session = *static_cast<Session*>(context);
    if (event == MU_CONTENT_BOOT)
      session.disabled = (flags & (MU_CONTENT_REPLAY | MU_CONTENT_ONLINE_TEST)) != 0;
    if (session.disabled || (flags & (MU_CONTENT_VANILLA_ONLY | MU_CONTENT_VANILLA_GAME)) ||
        (event == MU_CONTENT_BEFORE_OPEN && (flags & (MU_CONTENT_REPLAY | MU_CONTENT_ONLINE_ACTIVE)))) return;
    if (!session.enabled()) return;

    if (event != MU_CONTENT_BEFORE_OPEN) {
      const auto ready = generation();
      if (event == MU_CONTENT_CHANGE_READY && ready == session.drained) return;
      session.drained = ready;
    }
    for (const auto& target : menu_screens()) {
      std::string normalized = "/" + target;
      std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                     [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
      // The installer runs on a worker. Snapshot the two Slippi presentation
      // archives here, where the engine permits reading the live FST.
      if (event == MU_CONTENT_BOOT && target != "MnSlChr.usd" && session.services->read_presentation_base) {
        std::vector<uint8_t> bytes;
        if (session.read_base(normalized, &bytes) == MU_CONTENT_OK)
          remember_install_base(target, std::move(bytes));
      }
      if (!path || normalized == path) session.update(target, normalized);
    }
  }
};

Session session;

}  // namespace

MuContentProvider provider(const MuContentServices* services, bool (*enabled)()) {
  session = {};
  session.services = services;
  session.enabled = enabled;
  return {&session, Session::refresh};
}

bool css_background_active() {
  const auto css = session.publications.find("/mnslchr.usd");
  return css != session.publications.end() && css->second.live && css->second.css_background;
}

}  // namespace host::menu_mods
