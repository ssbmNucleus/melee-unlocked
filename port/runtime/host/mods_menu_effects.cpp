// Verified downloads and checklist entries for Particles posts.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "mod_browser.h"

#include <set>

namespace host::mods_menu {
namespace menu_internal {

bool open_effect_parts_locked(Post post) {
  const std::string title = post.title;
  return open_parts_locked(title, "Installed. Use Manage - Particles", [post = std::move(post)]() mutable {
    using host::cosmetics::EffectFile;
    using host::cosmetics::EffectPart;
    PartOffer offer;
    if (post.count > 1) {
      const std::string key = pack_key(kEffects, 0, post.mod_id);
      fetch_pack(key);
      std::lock_guard<std::mutex> lock(g_mutex);
      const auto it = g_pack_lists.find(key);
      if (it != g_pack_lists.end() && it->second.status == kReady) post = it->second.post;
      else if ((int)post.cards.size() < post.count) {
        offer.error = "The post's files could not be read.";
        return offer;
      }
    }
    std::vector<EffectPart> parts;
    std::vector<std::string> filenames;
    size_t bytes = 0;
    const auto too_large = [&] {
      offer.error = "This post has too much effect data.";
      offer.rows.clear();
      return offer;
    };
    for (const auto& card : post.cards) {
      if (parts.size() >= 256) return too_large();
      std::vector<EffectFile> files;
      host::mod_browser::CardKind kind;
      kind.kind = host::mod_browser::CardKind::kEffect;
      kind.effect_files = &files;
      const auto download = card.download_url.empty()
          ? host::mod_browser::install_export(card.mod_id, card.file_id, card.export_url, card.file_name, {}, card.sha256, kind)
          : host::mod_browser::install_file(card.mod_id, card.file_id, card.download_url, card.file_name, {},
                                            card.sha256, card.size, kind);
      if (!download.ok) {
        if (download.verdict == "broken") {
          parts.push_back({{}, card.file_name, {}, "Its effect data is damaged.", {}, 0, true});
          filenames.push_back(card.file_name);
          continue;
        }
        offer.error = download.message.empty() ? "The post's files could not be read." : download.message;
        offer.rows.clear();
        return offer;
      }
      for (const auto& file : files) {
        auto listed = host::cosmetics::inspect_effect_parts(file);
        if (listed.empty()) listed.push_back({{}, file.name, {}, "No visual changes found."});
        for (auto& part : listed) {
          const bool duplicate = std::any_of(parts.begin(), parts.end(), [&](const EffectPart& previous) {
            return previous.target == part.target && previous.name == part.name &&
                   previous.reason == part.reason && previous.bytes == part.bytes;
          });
          if (duplicate) continue;
          bytes += part.bytes.size();
          if (bytes > host::cosmetics::kMaxAssetBytes || parts.size() >= 256) return too_large();
          part.variant = card.variant;
          parts.push_back(std::move(part));
          filenames.push_back(file.name);
        }
      }
    }
    for (size_t i = 0; i < parts.size(); ++i) {
      const auto& part = parts[i];
      std::string label = part.name;
      if (std::count_if(parts.begin(), parts.end(), [&](const EffectPart& other) { return other.name == part.name; }) > 1)
        label += " - " + (part.variant.empty() ? filenames[i] : part.variant);
      auto reason = part.reason;
      if (reason.size() > 36) {
        host::log("mods menu: %s refused: %s", label.c_str(), reason.c_str());
        reason = part.broken ? "Its effect data is damaged." : "File layout differs from the game.";
      }
      offer.rows.push_back({std::move(label), part.broken ? "Broken" : reason.empty() ? "" : "Refused", reason});
    }
    host::log("mods menu: post %d offers %zu effect parts", post.mod_id, parts.size());
    if (std::any_of(parts.begin(), parts.end(), [](const EffectPart& part) { return part.reason.empty(); }))
      offer.install = [title = post.title, parts = std::move(parts)](const auto& indices, std::string* error) {
        std::vector<EffectPart> chosen;
        for (const auto index : indices) chosen.push_back(parts[index]);
        const auto result = host::cosmetics::install_effect_parts(title, chosen);
        if (result.ok) {
          std::lock_guard<std::mutex> lock(g_mutex);
          effects_installed_locked();
          std::set<std::string> targets;
          for (const auto& part : chosen)
            if (targets.insert(part.target).second) g_republish.emplace_back(part.target, FileKind::Effect);
        } else {
          *error = result.message;
        }
        return result.ok;
      };
    return offer;
  });
}

}  // namespace menu_internal
}  // namespace host::mods_menu
