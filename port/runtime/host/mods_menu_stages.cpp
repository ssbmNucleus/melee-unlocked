// The Mods menu's Stages (the category menu's second row); shared pieces in mods_menu_internal.h.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Stages opens on the six competitive stages in stage-select order. Manage also lists each other
// stage with installed looks. Both use the fighters' list's reply and change ops (9 to open a row,
// 10 to go back, 2 and 3 to step between stages with L and R).
// Browse: a stage is its posts from the site's /mods with its `stage` filter, one row each, as Characters
// lists them, each post narrowed to that stage's files. A Stadium post with one base file and each of the
// four transformations once installs the four with its base (Card::partners). Manage shows Vanilla
// first (the "Install all" row's kind), then
// every installed skin, with On, Off or Unusable in its box. Z toggles a row (op 11); A opens a skin's
// details or toggles Vanilla (op 7).

#include "mods_menu_internal.h"

namespace host::mods_menu {
namespace menu_internal {
// (MenuStage and kMenuStages, the six, are in mods_menu_internal.h: the list shows their names.)
#ifndef MU_STAGE_SKINS_DISABLED
constexpr int kMenuStageCount = (int)(sizeof kMenuStages / sizeof kMenuStages[0]);
int g_last_stage = 1;   // the stage last opened in Browse or Manage

const MenuStage* menu_stage(int filter) {
  return filter >= 1 && filter <= kMenuStageCount ? &kMenuStages[filter - 1] : nullptr;
}

std::string stage_param(int category, int filter) {
  const MenuStage* s = category == kStages ? menu_stage(filter) : nullptr;
  return s ? "&stage=" + encode(s->site) : std::string();
}

// Letters and digits, lower case: "Pokemon Stadium" and "Pokémon Stadium" and "pokemon-stadium" alike.
std::string stage_word(const std::string& text) {
  std::string k;
  for (size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = (unsigned char)text[i];
    if (c == 0xC3 && i + 1 < text.size() && ((unsigned char)text[i + 1] == 0xA9 || (unsigned char)text[i + 1] == 0x89)) {
      k += 'e';
      ++i;
    } else if (std::isalnum(c)) {
      k += (char)std::tolower(c);
    }
  }
  return k;
}

// A stage file's name with Stadium's English .usd read as its .dat ("GrPs.usd" -> "grps.dat").
std::string stage_file_key(const std::string& name) {
  std::string base = lower(base_of(name));
  if (base.size() > 4 && base.compare(base.size() - 4, 4, ".usd") == 0) base = base.substr(0, base.size() - 4) + ".dat";
  return base;
}

using host::cosmetics::stadium_form_index;

using host::cosmetics::StagePool;
using host::cosmetics::StagePoolMember;
using host::cosmetics::StageSlot;

// Stable filter IDs, even if the last skin of a stage is uninstalled while its page is open.
static const std::vector<StageSlot>& manage_stages() {
  static const auto stages = [] {
    std::vector<StageSlot> result;
    for (const auto& stage : kMenuStages) result.push_back({stage.target, stage.name});
    for (const auto& stage : host::cosmetics::stage_slots())
      if (!host::cosmetics::is_pool_stage(stage.target_path)) result.push_back(stage);
    return result;
  }();
  return stages;
}

static const StageSlot* manage_stage(int filter) {
  const auto& stages = manage_stages();
  return filter >= 1 && (size_t)filter <= stages.size() ? &stages[(size_t)filter - 1] : nullptr;
}

static const StagePool* pool_for(const std::vector<StagePool>& pools, const std::string& target) {
  for (const auto& pool : pools)
    if (pool.target_path == target) return &pool;
  return nullptr;
}

static std::vector<int> stage_filters(const std::vector<StagePool>& pools) {
  std::vector<int> filters;
  const auto& stages = manage_stages();
  const size_t count = g_mode == 1 ? stages.size() : (size_t)kMenuStageCount;
  for (size_t i = 0; i < count; ++i)
    if (i < (size_t)kMenuStageCount || pool_for(pools, stages[i].target_path)) filters.push_back((int)i + 1);
  return filters;
}

bool stages_have_vanilla_locked() {
  if (g_mode != 1 || g_category != kStages || g_picking) return false;
  const auto* stage = manage_stage(g_filter);
  return stage && stadium_form_index(stage->target_path) < 0;
}

// The stage file a stage card replaces, as its install would put it (mod_browser::install_file): the
// site's stage_file; the file's own name when it is a disc file's ("GrNBa.dat", "GrPs.usd", "GrPs2.dat");
// else the stage its name starts with ("GrNLaWaffle.dat"), or its post's stage.
std::string card_slot(const Card& c) {
  if (!c.stage_file.empty()) return c.stage_file;
  static const std::vector<host::cosmetics::StageSlot> slots = host::cosmetics::stage_slots();
  const std::string base = stage_file_key(c.file_name);
  for (const auto& s : slots)
    if (lower(s.target_path) == base) return s.target_path;
  return host::mod_browser::stage_slot_for(base_of(c.file_name), c.stage);
}

// One stage's cards of a post: the others left out. Each keeps the stage file it goes to (stage_file, so
// its install puts it there whatever its name), and in Pokemon Stadium's list a post with one base file
// and each transformation once has the four go with the base (installed after it, as Nana's file goes
// with Popo's). Any other mix of transformations is left out: a skin brings all four or none.
void narrow_stage_cards(std::vector<Card>& cards, int filter) {
  const MenuStage* s = menu_stage(filter);
  if (!s) return;
  const bool stadium = lower(s->target) == "grps.dat";
  std::vector<Card> kept, forms[4];
  for (auto& c : cards) {
    std::string slot = card_slot(c);
    // (a file the name rules do not place, in a post filed under this stage: this stage's own file)
    if (slot.empty() && (stage_word(c.stage) == stage_word(s->site) || stage_word(c.stage) == stage_word(s->name)))
      slot = s->target;
    const int form = stadium_form_index(slot);
    if (stadium && form >= 0) {
      forms[form].push_back(std::move(c));
      continue;
    }
    if (lower(slot) != lower(s->target)) continue;
    if (c.stage_file.empty() && stage_file_key(c.file_name) != lower(slot)) c.stage_file = slot;
    c.stage = s->name;
    kept.push_back(std::move(c));
  }
  if (stadium && kept.size() == 1 && kept[0].partners.empty() &&
      std::all_of(std::begin(forms), std::end(forms), [](const std::vector<Card>& f) { return f.size() == 1; }))
  {
    for (auto& f : forms) {
      f[0].stage = s->name;
      kept[0].partners.push_back(std::move(f[0]));
    }
    kept[0].description = "Comes with its own four transformations. " + kept[0].description;
  }
  cards = std::move(kept);
}

void narrow_stage_posts(std::vector<Post>& posts, int filter) {
  if (!menu_stage(filter)) return;
  for (auto& post : posts) narrow_stage_cards(post.cards, filter);
  posts.erase(std::remove_if(posts.begin(), posts.end(), [](const Post& p) { return p.cards.empty(); }), posts.end());
}

// Manage's page of one stage, with site details when available. Local imports get the same controls.
bool fetch_pool_page(const std::string& key, int mode, int category, int filter) {
  if (mode != 1 || category != kStages) return false;
  InstalledFiles by_file;
  const std::vector<Card> installed = scan_installed(kStages, &by_file);
  const auto known = [&](const std::string& id) -> const Card* {
    for (const auto& c : installed)
      if (c.asset_id == id) return &c;
    return nullptr;
  };
  Page result;
  result.status = kReady;
  const auto pools = host::cosmetics::stage_pools(true);
  const auto assets = host::cosmetics::assets();
  if (const StageSlot* s = manage_stage(filter)) {
    if (const auto* pool = pool_for(pools, s->target_path)) {
      for (const auto& m : pool->skins) {
        const Card* found = known(m.asset_id);
        Card c = found ? *found : Card{};
        c.asset_id = m.asset_id;
        c.kind = "stage_visual";
        c.title = m.name;
        c.stage = s->name;
        for (const auto& form : m.forms) {
          const Card* f = known(form);
          Card part = f ? *f : Card{};
          part.asset_id = form;
          part.kind = "stage_visual";
          if (part.title.empty()) part.title = m.name;
          c.partners.push_back(std::move(part));
        }
        if (!m.forms.empty()) c.description = "Comes with its own four transformations. " + c.description;
        // (a skin added another way than the site: its picture, when it has one)
        if (!found)
          for (const auto& a : assets)
            if (a.id == m.asset_id) c.local_picture = a.preview_path;
        result.cards.push_back(std::move(c));
      }
    }
  }
  if (result.cards.empty()) result.message = "No skins installed.";
  result.total = (int)result.cards.size();
  result.per_page = std::max<int>(1, result.total);
  result.has_next = false;
  std::lock_guard<std::mutex> lock(g_mutex);
  g_installed = std::move(by_file);
  g_installed_known = true;
  g_pages[key] = std::move(result);
  return true;
}

// Open with the last stage under the cursor.
bool stages_open_locked() {
  if (g_category != kStages) return false;
  g_picking = true;
  g_filter = g_last_stage;
  return true;
}

// Stages' own change ops; -1 for the ones Browse's posts share with Characters (more, retry, packs).
int stages_change_locked(int op, int row) {
  if (g_category != kStages) return -1;
  const auto pools = g_mode == 1 ? host::cosmetics::stage_pools(true) : std::vector<StagePool>{};
  const auto filters = stage_filters(pools);
  const int rows = (int)filters.size();
  if (g_picking) {
    if (op != 9 || row < 0 || row >= rows) return 0;
    g_filter = g_last_stage = filters[(size_t)row];
    g_picking = false;
    g_page = 0;
    g_more = -1;
    g_pack = 0;
    g_pack_page = 0;
    if (g_mode == 1) forget_pages_locked();   // the pool as it is now
    host::log("mods menu: stage %s", manage_stage(g_filter)->name.c_str());
    return 1;
  }
  if (op == 10 || op == 2 || op == 3) {
    if (g_pack != 0) return 0;
    if (op == 10) {
      g_picking = true;
      g_query.clear();
      g_query_id = 0;
      host::log("mods menu: back to the stages");
    } else {
      const auto it = std::find(filters.begin(), filters.end(), g_filter);
      const int at = it == filters.end() ? (op == 3 ? rows - 1 : 0) : (int)(it - filters.begin());
      g_filter = filters[(size_t)((at + (op == 3 ? 1 : rows - 1)) % rows)];
      if (g_mode == 1) forget_pages_locked();
      host::log("mods menu: stage %s", manage_stage(g_filter)->name.c_str());
    }
    g_last_stage = g_filter;
    g_page = 0;
    g_more = -1;
    return 1;
  }
  if ((op == 7 || op == 11) && g_mode == 1) {
    const StageSlot* stage = manage_stage(g_filter);
    if (!stage || g_blocked.load()) return 0;
    const auto* pool = pool_for(pools, stage->target_path);
    const bool vanilla = stages_have_vanilla_locked() && (op == 7 || row == 0);
    std::string error;
    bool set;
    if (vanilla) {
      set = host::cosmetics::set_pool_vanilla(stage->target_path, pool && !pool->vanilla_on, &error);
    } else {
      const auto rows = rows_locked(current_locked());
      if (op != 11 || !pool || row < 0 || (size_t)row >= rows.size() || !rows[(size_t)row].card) return 0;
      const Card& card = *rows[(size_t)row].card;
      if (state_locked(card) != kInstalled) return 0;
      const auto skin = std::find_if(pool->skins.begin(), pool->skins.end(),
                                    [&](const auto& member) { return member.asset_id == card.asset_id; });
      if (skin == pool->skins.end()) return 0;
      if (!skin->refusal.empty()) return 0;
      set = host::cosmetics::set_stage_skin_enabled(skin->asset_id, !skin->enabled, &error);
    }
    if (!set) host::log("mods menu: %s: %s", stage->name.c_str(), error.c_str());
    if (set && !host::cosmetics::is_pool_stage(stage->target_path))
      g_republish.emplace_back(stage->target_path, FileKind::Stage);
    return set ? 1 : 0;
  }
  return -1;
}


// The stage picker and each stage's Manage rows. Browse posts use the shared list response.
bool stages_list_locked(int first, int count, std::vector<uint8_t>& reply) {
  if (g_category != kStages || (!g_picking && g_mode != 1)) return false;
  count = std::clamp(count, 0, 60);
  const auto pools = g_mode == 1 ? host::cosmetics::stage_pools(true) : std::vector<StagePool>{};
  if (g_picking) {
    const auto filters = stage_filters(pools);
    const int n = (int)filters.size();
    const auto at = std::find(filters.begin(), filters.end(), g_filter);
    write_gallery_list_head(reply, kReady, (unsigned)n,
                            (unsigned)(at == filters.end() ? 0 : (int)(at - filters.begin())), 0, 1,
                            "", "Choose a stage", "");
    for (int i = std::max(first, 0); i < first + count && i < n; ++i) {
      const auto& stage = *manage_stage(filters[(size_t)i]);
      const auto* pool = pool_for(pools, stage.target_path);
      write_gallery_list_row(reply, drawable(stage.name, 39),
                             pool && !pool->skins.empty() ? std::to_string(pool->skins.size()) + " skins" : "", 0);
    }
    return true;
  }
  // Manage: one stage's looks.
  const Page& page = current_locked();
  const auto rows = rows_locked(page);
  const int n = (int)rows.size();
  const auto* stage = manage_stage(g_filter);
  const auto* pool = stage ? pool_for(pools, stage->target_path) : nullptr;
  const std::string stage_filter = stage ? drawable(stage->name, 47) : "";
  std::string message = page.status == kLoading ? "Loading..." : page.message;
  if (page.status == kReady && pool && !pool->skins.empty()) {
    const auto enabled = std::count_if(pool->skins.begin(), pool->skins.end(),
                                      [](const auto& member) { return member.enabled; });
    const auto on = enabled + (stages_have_vanilla_locked() && pool->vanilla_on ? 1 : 0);
    message = stages_have_vanilla_locked() && on == 1 ? "Keep one look on" : std::to_string(on) + " on";
  }
  write_gallery_list_head(reply, (unsigned)page.status, (unsigned)n, 0, 0,
                          (unsigned)(4 | (page.slow ? 16 : 0)), stage_filter, drawable(message, 47), "");
  for (int i = std::max(first, 0); i < first + count && i < n; ++i) {
    const ViewRow& r = rows[(size_t)i];
    if (r.kind == kRowInstallAll) {
      write_gallery_list_row(reply, "Vanilla", pool && !pool->vanilla_on ? "Off" : "On",
                             (unsigned)(kInstalled | 0x80));
      continue;
    }
    const StagePoolMember* member = nullptr;
    if (pool) {
      const auto skin = std::find_if(pool->skins.begin(), pool->skins.end(),
                                    [&](const auto& look) { return look.asset_id == r.card->asset_id; });
      if (skin != pool->skins.end()) member = &*skin;
    }
    write_gallery_list_row(reply, row_name(r.card->title),
                           member ? (!member->refusal.empty() ? "Unusable" : member->enabled ? "On" : "Off") : "",
                           (unsigned)state_locked(*r.card));
  }
  return true;
}
#else
std::string stage_param(int, int) { return {}; }
bool stages_have_vanilla_locked() { return false; }
void narrow_stage_cards(std::vector<Card>&, int) {}
void narrow_stage_posts(std::vector<Post>&, int) {}
bool fetch_pool_page(const std::string&, int, int, int) { return false; }
bool stages_open_locked() { return false; }
int stages_change_locked(int, int) { return -1; }
bool stages_list_locked(int, int, std::vector<uint8_t>&) { return false; }
#endif

// A stage file's stage: the game's own name for it ("GrNBa.dat" -> "Battlefield"), else the post's.
std::string stage_of_file(const std::string& file_name, const std::string& post_stage) {
  const std::string base = lower(base_of(file_name));
  static const std::vector<host::cosmetics::StageSlot> slots = host::cosmetics::stage_slots();
  for (const auto& s : slots) {
    const std::string target = lower(s.target_path);
    const std::string stem = target.substr(0, target.find('.'));
    if (base == target || (!stem.empty() && base.rfind(stem + ".", 0) == 0)) return s.name;
  }
  return post_stage;
}

// The site's stage_file ("GrNBa.dat"; null when its export would refuse the file) as one of this
// game's stage slots, spelled as the slot is; "" when it names none. `name` gets the slot's stage.
std::string stage_slot_of(const std::string& stage_file, std::string* name) {
  if (stage_file.empty() || stage_file.size() > 32) return {};
  static const std::vector<host::cosmetics::StageSlot> slots = host::cosmetics::stage_slots();
  // (the site files Pokemon Stadium as its English file, "GrPs.usd": the slot is the .dat's, which serves both)
  std::string wanted = lower(stage_file);
  if (wanted.size() > 4 && wanted.compare(wanted.size() - 4, 4, ".usd") == 0) wanted = wanted.substr(0, wanted.size() - 4) + ".dat";
  for (const auto& s : slots)
    if (lower(s.target_path) == wanted) {
      if (name) *name = s.name;
      return s.target_path;
    }
  return {};
}

}  // namespace menu_internal
}  // namespace host::mods_menu
