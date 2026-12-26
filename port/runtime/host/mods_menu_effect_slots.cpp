// Particles Gallery navigation and the per-player Manage picker.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_slots.h"
#include "mods_menu_internal.h"

namespace host::mods_menu {
namespace menu_internal {
namespace {

using host::cosmetics::EffectSlots;

// The fighters' effect files that have moves (effect_slots.cpp's table): clones share one.
const char* table_file(const std::string& fighter) {
  static const std::map<std::string, const char*> files = {
      {"bowser", "EfKpData.dat"},     {"captainfalcon", "EfCaData.dat"}, {"donkeykong", "EfDkData.dat"},
      {"drmario", "EfMrData.dat"},    {"falco", "EfFxData.dat"},         {"fox", "EfFxData.dat"},
      {"ganondorf", "EfGnData.dat"},  {"iceclimbers", "EfIcData.dat"},   {"jigglypuff", "EfPrData.dat"},
      {"kirby", "EfKbData.dat"},      {"link", "EfLkData.dat"},          {"luigi", "EfLgData.dat"},
      {"mario", "EfMrData.dat"},      {"marth", "EfMsData.dat"},         {"mewtwo", "EfMtData.dat"},
      {"ness", "EfNsData.dat"},       {"peach", "EfPeData.dat"},         {"pichu", "EfPkData.dat"},
      {"pikachu", "EfPkData.dat"},    {"roy", "EfFeData.dat"},           {"samus", "EfSsData.dat"},
      {"sheik", "EfZdData.dat"},      {"yoshi", "EfYsData.dat"},         {"younglink", "EfLkData.dat"},
      {"zelda", "EfZdData.dat"}};
  const auto it = files.find(fighter_key(fighter));
  return it == files.end() ? nullptr : it->second;
}

std::string file_of_filter(int filter) {
  if (filter <= 0 || filter >= (int)characters().size()) return {};
  const char* f = table_file(characters()[(size_t)filter]);
  return f ? f : std::string();
}

std::string article_file(int fighter) {
  Card card;
  card.character = characters()[fighter];
  return fighter_file_code(card) + ".dat";
}

// "Fox and Falco": the fighters of a file, in roster order.
std::string file_label(const std::string& target) {
  std::vector<std::pair<int, std::string>> who;
  for (size_t i = 1; i < characters().size(); ++i)
    if (const char* f = table_file(characters()[i]); f && lower(f) == lower(target))
      who.emplace_back(roster_index(characters()[i]), characters()[i]);
  std::sort(who.begin(), who.end());
  std::string out;
  for (size_t i = 0; i < who.size(); ++i) out += (i ? " and " : "") + who[i].second;
  if (!out.empty()) return out;
  if (lower(target) == "efcodata.dat") return "Common effects";
  if (lower(target) == "efmndata.dat") return "Menu effects";
  for (const auto& asset : host::cosmetics::assets())
    if (asset.target_path == target && !asset.effect_part.empty()) {
      if (lower(target) == "plfx.dat" || lower(target) == "plfc.dat") return asset.character + " blaster";
      return asset.character + " effects";
    }
  return target;
}

// What the lists show of one file: its moves and their effects now, and the installed effects' names.
struct FxView {
  bool ok = false;
  std::string target, error;
  EffectSlots slots;
  std::map<std::string, std::string> names;
};

FxView make_view(const std::string& target) {
  FxView v;
  v.target = target;
  v.ok = host::cosmetics::effect_slots_of(target, &v.slots, &v.error);
  for (const auto& a : host::cosmetics::assets())
    if (a.kind == "effect_visual" && a.available) v.names[a.id] = a.name;
  return v;
}

// Browse: 0 the fighters (g_picking) or a fighter's posts; 1 a fighter's moves; 2 a move's effects.
// Manage: 0 the fighters with effects; 1 a fighter's moves; 3 every effect installed (Manage's cards).
enum Level { kFxNone, kFxMoves, kFxSources, kFxInstalled, kFxPlayers, kFxParts, kFxFolders, kFxCreate, kFxLayers, kFxPaint };
int g_level = kFxNone;
int g_move = 0;            // the moves' row chosen (0 "All effects")
int g_start = 0;           // the row the next list built starts on
bool g_from_more = false;  // Browse: the posts were opened by "Get more": B is the move's effects again
int g_busy = 0;            // changes on their way (the install queue)
unsigned g_player = 0;
std::string g_pick_error;
FxView g_view;
std::vector<std::pair<std::string, std::string>> editor_moves;
std::vector<std::string> g_files;   // Manage: the files with effects installed, in roster order

std::string name_of(const FxView& v, const std::string& id) {
  const auto it = v.names.find(id);
  return it == v.names.end() ? id : it->second;
}

// "All effects - ": the effect served whole, the one effect of every move changed, "Standard" or "Mixed".
std::string all_source(const FxView& v) {
  if (!v.slots.whole_id.empty()) return name_of(v, v.slots.whole_id);
  std::string one;
  bool standard = false, mixed = false;
  for (const auto& s : v.slots.slots) {
    if (s.source_id.empty()) { standard = true; continue; }
    if (!one.empty() && one != s.source_id) mixed = true;
    one = s.source_id;
  }
  if (one.empty()) return "Standard";
  return mixed || standard ? "Mixed" : name_of(v, one);
}

struct FxRow {
  std::string name, right, slot, id;
  bool more = false;
};

// "Move - Source" in a row's 39 characters: a long source cut at its end ("Shared effects - American
// Falcon..."), so the move stays whole (row_name would cut the middle, the dash with it).
std::string move_and_source(const std::string& move, const std::string& source) {
  const std::string both = move + " - " + source;
  const size_t room = 39 > move.size() + 3 ? 39 - move.size() - 3 : 0;
  if (both.size() <= 39 || room < 8) return both;
  std::string start = source.substr(0, room - 3);
  const size_t cut = start.rfind(' ');
  if (cut != std::string::npos && cut >= start.size() / 2) start.resize(cut);
  while (!start.empty() && (start.back() == ' ' || start.back() == '-' || start.back() == ',')) start.pop_back();
  return move + " - " + start + "...";
}

std::string player_name(unsigned player) { return player ? "P" + std::to_string(player) : "Everyone"; }

struct PartChoice {
  FxRow row;
  std::vector<std::string> choices;
};

std::vector<PartChoice> player_parts(const std::string& target, unsigned player) {
  using namespace host::cosmetics;
  std::map<std::string, std::vector<AssetInfo>> parts;
  for (const auto& asset : assets())
    if (asset.target_path == target && !asset.effect_part.empty()) parts[asset.effect_part].push_back(asset);
  std::vector<PartChoice> rows;
  for (const auto& [name, installed] : parts) {
    const auto pick = effect_pick(target, name, player);
    const std::string& id = !pick.color.empty() ? pick.color : !pick.texture.empty() ? pick.texture : pick.model;
    PartChoice part;
    part.row.slot = name;
    part.row.id = id;
    part.row.name = move_and_source(name, id.empty() ? "Standard" : "Broken");
    for (const auto& asset : installed) {
      if (asset.available) part.choices.push_back(asset.id);
      if (asset.id == id && asset.available) part.row.name = move_and_source(name, asset.name);
      if (!asset.available) part.row.right = "Broken";
    }
    part.choices.push_back({});
    rows.push_back(std::move(part));
  }
  return rows;
}

std::vector<FxRow> move_rows(const FxView& v) {
  std::vector<FxRow> rows;
  if (!v.ok) return rows;
  rows.push_back({move_and_source("All effects", all_source(v)),
                  v.slots.effects.empty() ? "" : things(kEffects, (int)v.slots.effects.size()),
                  host::cosmetics::effect_slots::kAllSlots, ""});
  for (const auto& s : v.slots.slots) {
    const std::string source = !v.slots.whole_id.empty() ? name_of(v, v.slots.whole_id)
                             : s.source_id.empty()       ? "Standard"
                                                         : name_of(v, s.source_id);
    rows.push_back({move_and_source(s.name, source), s.choices.empty() ? "" : things(kEffects, (int)s.choices.size()), s.name, ""});
  }
  // Fighter items use per-player picks in Manage. Browse offers only Get more
  // for these rows, so it never writes them into the shared Ef archive.
  if (g_mode == 0 && g_filter > 0 && g_filter < (int)characters().size()) {
    const auto own = article_file(g_filter);
    for (const auto& [file, move] : editor_moves)
      if (file == own) rows.push_back({move, "Per player", move, ""});
  }
  return rows;
}

// A move's effects: each installed one that changes it ("In use" on the one it shows), "Standard",
// "Get more" (Browse). "All effects": every installed effect of the file.
std::vector<FxRow> source_rows(const FxView& v, int move, bool more) {
  std::vector<FxRow> rows;
  if (!v.ok) return rows;
  const auto& all = host::cosmetics::effect_slots::kAllSlots;
  if (move <= 0) {
    bool any = !v.slots.whole_id.empty();
    for (const auto& s : v.slots.slots) any = any || !s.source_id.empty();
    for (const auto& id : v.slots.effects) {
      if (!v.names.count(id)) continue;
      int mine = 0, others = 0;
      for (const auto& s : v.slots.slots)
        if (!s.source_id.empty()) ++(s.source_id == id ? mine : others);
      const std::string right = v.slots.whole_id == id ? "In use" : mine > 0 && others == 0 ? "In use" : mine > 0 ? "Part used" : "";
      rows.push_back({name_of(v, id), right, all, id});
    }
    rows.push_back({"Standard", any ? "" : "In use", all, ""});
  } else if ((size_t)move <= v.slots.slots.size()) {
    const auto& s = v.slots.slots[(size_t)move - 1];
    const bool whole = !v.slots.whole_id.empty();
    for (const auto& id : s.choices)
      if (v.names.count(id)) rows.push_back({name_of(v, id), !whole && s.source_id == id ? "In use" : "", s.name, id});
    rows.push_back({"Standard", !whole && s.source_id.empty() ? "In use" : "", s.name, ""});
  }
  if (more) {
    FxRow get;
    get.name = "Get more";
    get.more = true;
    rows.push_back(std::move(get));
  }
  return rows;
}

// Manage: the files with effects installed that have moves, in roster order.
std::vector<std::string> files_installed() {
  std::vector<std::pair<int, std::string>> found;
  for (const auto& a : host::cosmetics::assets()) {
    if (a.kind != "effect_visual") continue;
    bool known = !a.effect_part.empty();
    int order = 100;
    for (size_t i = 1; i < characters().size(); ++i)
      if (const char* f = table_file(characters()[i]); f && lower(f) == lower(a.target_path)) {
        known = true;
        order = std::min(order, roster_index(characters()[i]));
      }
    if (known && std::none_of(found.begin(), found.end(), [&](const auto& f) { return lower(f.second) == lower(a.target_path); }))
      found.emplace_back(order, a.target_path);
  }
  std::sort(found.begin(), found.end());
  std::vector<std::string> out;
  for (auto& f : found) out.push_back(std::move(f.second));
  return out;
}

int effects_of_file(const std::string& target) {
  int n = 0;
  for (const auto& a : host::cosmetics::assets())
    if (a.kind == "effect_visual" && lower(a.target_path) == lower(target)) ++n;
  return n;
}

// A change of one move (or "All effects") on the install queue: the file composed again, then published.
void queue_set_locked(const std::string& target, const std::string& slot, const std::string& id) {
  Job job;
  job.kind = Job::kEffectSet;
  job.key = target;
  job.fx_slot = slot;
  job.card.asset_id = id;
  ++g_busy;
  queue_install_locked(std::move(job));
}

void head_of(std::vector<uint8_t>& reply, int status, int rows, int start, int flags, const std::string& filter,
             const std::string& message, const char* title) {
  write_gallery_list_head(reply, (unsigned)status, (unsigned)rows,
                          (unsigned)std::clamp(start, 0, std::max(0, rows - 1)), 0, (unsigned)flags,
                          drawable(filter, 47), drawable(message, 47), title);
}

// The bar's words where the game shows the message alone (a list of fighter rows): what the list is
// of, then what to do ("Captain Falcon  -  Choose a move"), or the words alone when both do not fit
// the 36 characters the bar shows in full (mu_mods_gallery_draw.c BAR_ROOM).
std::string bar_words(const std::string& of, const std::string& words) {
  const std::string both = of + "  -  " + words;
  return !of.empty() && both.size() <= 36 ? both : words;
}

void rows_of(std::vector<uint8_t>& reply, const std::vector<FxRow>& rows, int first, int count) {
  count = std::clamp(count, 0, 60);
  for (int i = std::max(first, 0); i < first + count && i < (int)rows.size(); ++i) {
    write_gallery_list_row(reply, row_name(rows[(size_t)i].name), drawable(rows[(size_t)i].right, 11), 0);
  }
}

}  // namespace

namespace slots = host::cosmetics::effect_slots;
struct EffectFolder {
  std::string name, message;
  std::vector<size_t> indices;  // Original ColorDraft choices, including those shared by two fighters.
  int cursor = 0;
};
static std::vector<EffectFolder> folders;
static int folder;

static void open_folders() {
  if (!folders.empty()) return;
  std::map<std::string, std::vector<size_t>> by_file;
  EffectFolder shared{"Shared", "Applies to everyone"};
  for (size_t i = 0; i < editor_moves.size(); ++i) {
    const auto& file = editor_moves[i].first;
    if (host::cosmetics::effect_is_shared(file)) shared.indices.push_back(i);
    else by_file[lower(file)].push_back(i);
  }
  for (int fighter : roster_filters()) {
    const auto file = file_of_filter(fighter);
    const auto& name = characters()[fighter];
    auto indices = by_file[lower(file)];
    const auto& own = by_file[lower(article_file(fighter))];
    indices.insert(indices.end(), own.begin(), own.end());
    if (indices.empty()) continue;
    std::string hint = "Choose a move";
    if (own.empty()) {
      for (int other : roster_filters())
        if (other != fighter && file_of_filter(other) == file) hint = "Also applies to " + characters()[other];
    }
    folders.push_back({name, bar_words(name, hint), std::move(indices)});
  }
  folders.push_back(std::move(shared));
  folder = 0;
}

bool effect_folder_icon_locked(int row, std::vector<uint8_t>* rgba, int* width, int* height) {
  return g_category == kEffects && g_level == kFxFolders && row >= 0 && row < int(folders.size()) &&
         slots::folder_icon(folders[row].name, rgba, width, height);
}

using slots::palettes;
static int page, selected_layer, shade, palette;
static bool solo;
constexpr int per_page = 4;
static slots::ColorDraft draft;

static int visible_layers() { return std::min(per_page, int(draft.layers.size()) - page); }

bool effect_preview_locked(int row, std::vector<uint8_t>& reply) {
  if (g_category != kEffects || g_mode != 1 || (g_level != kFxPaint && g_level != kFxLayers) ||
      draft.bytes.empty()) return false;
  if (row == 1 && !solo) {
    Card card;
    card.character = folders[folder].name;
    return draft.actor(fighter_file_code(card), reply);
  }
  if (row == 2 && !solo) return draft.common_bank(reply);
  if (row != 0) return false;
  const auto& layer = draft.layers[selected_layer];
  reply.push_back(draft.article_joint ? 2 : 1);
  const uint32_t mask = !solo ? draft.models : layer.model < 0 ? 0 : 1u << layer.model;
  put_u32(reply, draft.article_joint ? draft.article_joint : mask);
  put_u32(reply, uint32_t(draft.bytes.size()));
  reply.insert(reply.end(), draft.bytes.begin(), draft.bytes.end());
  // Swatches below a part, or four chips beside each row of the parts list.
  const bool list = g_level == kFxLayers;
  const size_t first = shade / 16 * 16;
  const size_t n = list ? visible_layers() * 4 : std::min<size_t>(16, layer.colors.size() - first);
  reply.push_back(uint8_t(n));
  reply.push_back(list ? 255 : uint8_t(shade - first));
  for (size_t i = 0; i < n; ++i) {
    const auto& colors = list ? draft.layers[page + i / 4].colors : layer.colors;
    const size_t j = list ? i % 4 : first + i;
    put_u32(reply, j < colors.size() ? (colors[j].rgb << 8 | 255) : 0);
  }
  reply.push_back(solo);
  for (const auto& l : draft.layers)
    if (l.generator >= 0 && (!solo || &l == &layer)) put_u32(reply, l.generator);
  return true;
}

static std::string palette_name(int p) { return p < 0 ? "Custom" : p ? palettes[p - 1].name : "Standard"; }

static void paint(int row, int direction) {
  const auto previous = draft.layers;
  const auto old_palette = palette;
  auto& layer = draft.layers[selected_layer];
  auto& colors = layer.colors;
  const bool all = g_level == kFxLayers;
  if (colors.empty() && !all) {
    if (layer.model < 0) return;
    if (row == 0) layer.pass = (layer.pass + 4 + direction) % 4;
    else if (row >= 2) layer.pass = row - 1;
  } else if (row == 0) {
    int& pick = all ? palette : layer.palette;
    const int n = int(std::size(palettes)) + 1;
    pick = (std::max(0, pick) + n + direction) % n;
    for (auto& l : draft.layers) {
      if (!all && &l != &layer) continue;
      l.tint = l.palette = pick;
      for (auto& c : l.colors) {
        const auto v = c.original;
        const auto light = ((v >> 16) + 2 * ((v >> 8) & 255) + (v & 255)) >= 480;
        c.rgb = !pick ? v : light ? palettes[pick - 1].light : palettes[pick - 1].dark;
      }
    }
  } else if (row == 1) {
    shade = (shade + int(colors.size()) + direction) % int(colors.size());
    return;
  } else {
    auto& rgb = colors[shade].rgb;
    const unsigned shift = (4 - row) * 8;
    const unsigned value = ((rgb >> shift) + 17 * direction) & 255;
    rgb = (rgb & ~(255u << shift)) | (value << shift);
    layer.palette = -1;
  }
  if (!all) palette = -1;
  if (!draft.paint()) {
    draft.layers = previous;
    palette = old_palette;
    g_pick_error = "Cannot share this change.";
  }
}

static void save_draft() {
  Job job;
  job.kind = Job::kMenuParts;
  job.menu_parts = [part = draft, player = g_player, fighter = folders[folder].name] {
    std::string message;
    const bool saved = part.save(fighter, player, &message);
    std::lock_guard<std::mutex> lock(g_mutex);
    --g_busy;
    if (saved) {
      g_republish.emplace_back(part.target, FileKind::Effect);
      forget_pages_locked();
    }
    g_pick_error = saved ? "Saved for " + player_name(player) : "Could not save this effect.";
    host::log("mods menu: editor %s for P%u: %s", part.name.c_str(), player, message.c_str());
  };
  ++g_busy;
  queue_install_locked(std::move(job));
}

// The level-markers the game reads (head's title; mu_mods_category_effects.c).
constexpr const char* kTitleMoves = "moves";
constexpr const char* kTitleSources = "sources";
constexpr const char* kTitleFiles = "files";
constexpr const char* kTitleCycle = "cycle";
constexpr const char* kTitleInstalled = "All installed";

bool effects_open_locked() {
  folders.clear();
  g_level = kFxNone;
  g_from_more = false;
  g_start = 0;
  g_pick_error.clear();
  if (g_category != kEffects) return false;
  editor_moves = slots::ColorDraft::choices();
  if (g_mode != 1) return false;
  // Manage: the fighters with effects installed first.
  g_picking = true;
  g_files = files_installed();
  host::log("mods menu: Manage, Effects, %zu fighter file(s) with effects", g_files.size());
  return true;
}

int effects_change_locked(int op, int row) {
  if (g_category != kEffects) return -1;
  if (g_mode == 0) {
    if (g_picking && g_level == kFxNone) {
      // A fighter: its moves, when its effects have them (else its posts, as before).
      const auto& order = roster_filters();
      if (op != 9 || row < 0 || row >= (int)order.size()) return -1;
      const std::string target = file_of_filter(order[(size_t)row]);
      if (target.empty()) return -1;
      FxView v = make_view(target);
      if (!v.ok || v.slots.slots.empty()) {
        host::log("mods menu: %s: no moves (%s): its posts", target.c_str(), v.error.c_str());
        return -1;
      }
      g_filter = g_last_fighter = order[(size_t)row];
      g_view = std::move(v);
      g_level = kFxMoves;
      g_start = 0;
      host::log("mods menu: fighter %s: the moves of %s (%zu)", characters()[(size_t)g_filter].c_str(), target.c_str(),
                g_view.slots.slots.size());
      return 1;
    }
    if (g_picking && g_level == kFxMoves) {
      if (op == 10) {
        g_level = kFxNone;   // the fighters, on this one
        host::log("mods menu: back to the fighters");
        return 1;
      }
      const auto rows = move_rows(g_view);
      if (op != 9 || row < 0 || row >= (int)rows.size()) return 0;
      g_move = row;
      g_level = kFxSources;
      g_start = 0;
      const auto sources = source_rows(g_view, g_move, true);
      for (size_t i = 0; i < sources.size(); ++i)
        if (sources[i].right == "In use") g_start = (int)i;
      const auto target = (size_t)row > g_view.slots.slots.size() ? article_file(g_filter) : g_view.target;
      host::log("mods menu: move \"%s\" of %s", rows[(size_t)row].slot.c_str(), target.c_str());
      return 1;
    }
    if (g_picking && g_level == kFxSources) {
      if (op == 10) {
        g_level = kFxMoves;
        g_start = g_move;
        return 1;
      }
      const auto rows = source_rows(g_view, g_move, true);
      if (op != 9 || row < 0 || row >= (int)rows.size()) return 0;
      const FxRow& r = rows[(size_t)row];
      g_start = row;
      if (r.more) {
        // The fighter's posts (as before); B comes back here.
        g_picking = false;
        g_level = kFxNone;
        g_from_more = true;
        g_page = 0;
        g_more = -1;
        g_pack = 0;
        g_pack_page = 0;
        host::log("mods menu: get more for %s", characters()[(size_t)g_filter].c_str());
        return 1;
      }
      if (g_blocked.load() || g_busy > 0 || r.right == "In use") return 0;
      host::log("mods menu: %s of %s: %s", r.slot.c_str(), g_view.target.c_str(), r.id.empty() ? "Standard" : name_of(g_view, r.id).c_str());
      queue_set_locked(g_view.target, r.slot, r.id);
      return 1;
    }
    if (!g_picking && g_from_more && op == 10 && g_pack == 0) {
      // B in the posts "Get more" opened: the move's effects again (the ones installed since among them),
      // unless L and R went to another fighter's file.
      g_from_more = false;
      if (lower(file_of_filter(g_filter)) != lower(g_view.target)) return -1;
      g_view = make_view(g_view.target);
      g_picking = true;
      g_level = g_view.ok ? kFxSources : kFxNone;
      g_query.clear();
      g_query_id = 0;
      g_start = std::max(0, (int)source_rows(g_view, g_move, true).size() - 1);
      host::log("mods menu: back to the effects of a move");
      return 1;
    }
    return -1;
  }
  // Manage.
  if (g_level == kFxNone) {
    const int all = int(g_files.size()) + 1;
    if (op != 9 || row < 0 || row > all) return 0;
    if (row == all - 1) {
      open_folders();
      g_level = kFxFolders;
      g_start = folder;
      return 1;
    }
    if (row == all) {
      // Every effect installed (Manage's cards, as before): A removes one.
      g_level = kFxInstalled;
      g_picking = false;
      g_filter = 0;
      forget_pages_locked();
      host::log("mods menu: Manage Effects, all installed");
      return 1;
    }
    const auto& target = g_files[(size_t)row];
    g_player = host::cosmetics::effect_is_shared(target) ? 0 : 1;
    if (!player_parts(target, g_player).empty()) {
      g_view = {};
      g_view.target = target;
      g_level = g_player ? kFxPlayers : kFxParts;
      g_start = 0;
      g_pick_error.clear();
      return 1;
    }
    FxView v = make_view(target);
    if (!v.ok) {
      host::log("mods menu: %s: no moves (%s)", g_files[(size_t)row].c_str(), v.error.c_str());
      return 0;
    }
    g_view = std::move(v);
    g_level = kFxMoves;
    g_start = 0;
    host::log("mods menu: Manage, the moves of %s", g_view.target.c_str());
    return 1;
  }
  if (g_level == kFxPaint || g_level == kFxLayers) {
    if (g_busy) return 0;
    g_pick_error.clear();
    const bool list = g_level == kFxLayers;
    const int save = list ? visible_layers() + 1 : 5;
    if (op == 10) {
      if (list) {
        g_level = kFxCreate;
        g_start = folders[folder].cursor;
        draft = {};
      } else {
        g_level = kFxLayers;
        g_start = 0;
        solo = false;
        shade = 0;
      }
      return 1;
    }
    if (op == 9 && row == 6 && !list) {
      solo = !solo;
      return 1;
    }
    if ((op != 2 && op != 3 && op != 9) || row < 0 || row > save) return 0;
    g_start = row;
    const int direction = op == 2 ? -1 : 1;
    if (row == save) {
      if (op != 9) {
        if (g_player) g_player = (int(g_player) + direction + 3) % 4 + 1;
      } else if (g_blocked.load()) return 0;
      else if (draft.changed) save_draft();
      else g_pick_error = "Change a value first.";
    } else if (list && row) {
      if (op == 9) {
        selected_layer = page + row - 1;
        solo = true;
        g_start = shade = 0;
        g_level = kFxPaint;
      } else {
        const int pages = (int(draft.layers.size()) + per_page - 1) / per_page;
        page = ((page / per_page + pages + direction) % pages) * per_page;
        g_start = 0;
      }
    } else paint(row, direction);
    return 1;
  }
  if (g_level == kFxFolders) {
    const bool valid = row >= 0 && row < int(folders.size());
    if (valid) folder = row;
    if (op != 10) {
      if (op != 9 || !valid) return 0;
      g_level = kFxCreate;
      g_start = folders[folder].cursor;
      return 1;
    }
  }
  if (g_level == kFxCreate) {
    auto& f = folders[folder];
    const bool valid = row >= 0 && row < int(f.indices.size());
    if (valid) f.cursor = row;
    if (op == 10) {
      g_level = kFxFolders;
      g_start = folder;
      return 1;
    }
    if (op != 9 || !valid) return 0;
    draft = slots::ColorDraft::open(f.indices[row]);
    if (draft.bytes.empty()) return 0;
    g_start = shade = 0;
    g_player = host::cosmetics::effect_is_shared(draft.target) ? 0 : 1;
    page = selected_layer = palette = 0;
    solo = false;
    g_pick_error.clear();
    g_level = kFxLayers;
    return 1;
  }
  if (op == 10) {
    if (g_level == kFxParts && g_player) {
      g_level = kFxPlayers;
      g_start = int(g_player) - 1;
      return 1;
    }
    const bool installed = g_level == kFxInstalled;
    const std::string was = !installed && g_level != kFxFolders ? g_view.target : std::string();
    g_level = kFxNone;
    g_picking = true;
    g_files = files_installed();
    g_start = int(g_files.size()) + installed;
    for (size_t i = 0; i < g_files.size(); ++i)
      if (lower(g_files[i]) == lower(was)) g_start = (int)i;
    return 1;
  }
  if (g_level == kFxInstalled) return op == 2 || op == 3 ? 0 : -1;
  if (g_level == kFxPlayers) {
    if (op != 9 || row < 0 || row >= 4) return 0;
    g_player = unsigned(row + 1);
    g_level = kFxParts;
    g_start = 0;
    g_pick_error.clear();
    return 1;
  }
  if (g_level == kFxParts) {
    if (op != 9 || row < 0 || g_blocked.load() || g_busy > 0) return 0;
    const auto parts = player_parts(g_view.target, g_player);
    if (row >= (int)parts.size()) return 0;
    const auto& part = parts[(size_t)row];
    auto next = std::find(part.choices.begin(), part.choices.end(), part.row.id);
    if (next == part.choices.end() || ++next == part.choices.end()) next = part.choices.begin();
    if (*next == part.row.id) return 0;
    Job job;
    job.kind = Job::kEffectSet;
    job.fx_player = int(g_player);
    job.key = g_view.target;
    job.fx_slot = part.row.slot;
    job.card.asset_id = *next;
    g_start = row;
    g_pick_error.clear();
    ++g_busy;
    queue_install_locked(std::move(job));
    return 1;
  }
  // A fighter's moves: A steps a move to its next effect, then Standard, then its first again.
  const auto rows = move_rows(g_view);
  if (op != 9 || row < 0 || row >= (int)rows.size() || g_blocked.load() || g_busy > 0) return 0;
  const FxRow& r = rows[(size_t)row];
  const auto sources = source_rows(g_view, row, false);
  if (sources.size() < 2) return 0;   // Standard alone: nothing to step to
  size_t now = sources.size();
  for (size_t i = 0; i < sources.size(); ++i)
    if (sources[i].right == "In use") now = i;
  const FxRow& next = sources[now == sources.size() ? 0 : (now + 1) % sources.size()];
  g_start = row;
  host::log("mods menu: Manage, %s of %s: %s", r.slot.c_str(), g_view.target.c_str(),
            next.id.empty() ? "Standard" : name_of(g_view, next.id).c_str());
  queue_set_locked(g_view.target, next.slot, next.id);
  return 1;
}

bool effects_list_locked(int first, int count, std::vector<uint8_t>& reply) {
  if (g_category != kEffects) return false;
  const std::string busy = g_busy > 0 ? "Changing..." : "";
  if (g_mode == 0) {
    if (!g_picking || g_level == kFxNone) return false;   // the fighters, a fighter's posts: as before
    const std::string fighter = g_filter > 0 && g_filter < (int)characters().size() ? characters()[(size_t)g_filter] : "";
    if (g_level == kFxMoves) {
      const auto rows = move_rows(g_view);
      head_of(reply, kReady, (int)rows.size(), g_start, 1 | 4, fighter_label(fighter),
              bar_words(fighter_label(fighter), !busy.empty() ? busy : "Choose a move"), kTitleMoves);
      rows_of(reply, rows, first, count);
      return true;
    }
    const auto moves = move_rows(g_view);
    const auto rows = source_rows(g_view, g_move, true);
    const std::string move = g_move > 0 && g_move < (int)moves.size() ? moves[(size_t)g_move].slot : "All effects";
    head_of(reply, kReady, (int)rows.size(), g_start, 1 | 4, move,
            bar_words(move, !busy.empty() ? busy : "Choose its effect"), kTitleSources);
    rows_of(reply, rows, first, count);
    return true;
  }
  if (g_level == kFxNone) {
    std::vector<FxRow> rows;
    int all = 0;
    for (const auto& f : g_files) {
      const int n = effects_of_file(f);
      all += n;
      rows.push_back({file_label(f), things(kEffects, n), "", ""});
    }
    for (const auto& a : host::cosmetics::assets())
      if (a.kind == "effect_visual" &&
          std::none_of(g_files.begin(), g_files.end(), [&](const std::string& f) { return lower(f) == lower(a.target_path); }))
        ++all;
    rows.push_back({"Create effect", "New"});
    rows.push_back({"All installed", std::to_string(all), "", ""});
    head_of(reply, kReady, (int)rows.size(), g_start, 1, "", "Choose or create an effect",
            kTitleFiles);
    rows_of(reply, rows, first, count);
    return true;
  }
  if (g_level == kFxMoves) {
    const auto rows = move_rows(g_view);
    head_of(reply, kReady, (int)rows.size(), g_start, 1 | 4, file_label(g_view.target),
            bar_words(file_label(g_view.target), !busy.empty() ? busy : "A: Change"), kTitleCycle);
    rows_of(reply, rows, first, count);
    return true;
  }
  if (g_level == kFxFolders || g_level == kFxCreate || g_level == kFxLayers || g_level == kFxPaint) {
    std::vector<FxRow> rows;
    if (g_level == kFxFolders) {
      for (const auto& f : folders) rows.push_back({f.name, row_counted(int(f.indices.size()), "move")});
      head_of(reply, kReady, int(rows.size()), g_start, 5, "Create effect", "Create effect  -  Choose a fighter", "folders");
    } else if (g_level == kFxCreate) {
      const auto& f = folders[folder];
      for (size_t index : f.indices) rows.push_back({editor_moves[index].second});
      if (rows.empty()) rows.push_back({"No editable shared effects yet"});
      head_of(reply, kReady, int(rows.size()), g_start, 5, f.name,
              f.indices.empty() ? "Shared  -  B: Back" : f.message, "create");
    } else {
      const auto& l = draft.layers[selected_layer];
      const bool list = g_level == kFxLayers;
      std::string hint = solo ? "Solo   Z: Full   L R: Edit   B: Back" : "Full   Z: Solo   L R: Edit   B: Back";
      if (list) {
        rows.push_back({draft.name + " - All", palette_name(palette)});
        for (int i = page; i < page + visible_layers(); ++i) {
          auto& part = draft.layers[i];
          rows.push_back({part.label, part.colors.empty() ? part.model < 0 ? "View" : "Pass" :
                          row_counted(int(part.colors.size()), "color")});
        }
        hint = draft.layers.size() <= per_page ? "A: Part   L R: All colors" :
               "A: Part   L R: Page " + std::to_string(page / per_page + 1) + " of " +
               std::to_string((draft.layers.size() + per_page - 1) / per_page);
      } else if (l.colors.empty()) {
        static constexpr const char* passes[] = {"Standard", "Solid", "Blended", "Cutout"};
        if (l.model < 0) {
          rows.push_back({l.label, "View"});
          rows.push_back({"No separate colors"});
          rows.push_back({"Z - Show the full move"});
          rows.push_back({"B - Return to parts"});
          rows.push_back({""});
        } else {
          rows.push_back({l.label, passes[l.pass]});
          rows.push_back({"No color values"});
          for (unsigned i = 1; i <= 3; ++i) rows.push_back({passes[i], l.pass == i ? "On" : ""});
        }
      } else {
        const auto& c = l.colors[shade];
        static constexpr const char* types[] = {"Ink", "Particle", "Material", "Vertex"};
        rows.push_back({l.label, palette_name(l.palette)});
        rows.push_back({std::string(types[c.type]) + " color",
                        std::to_string(shade + 1) + " of " + std::to_string(l.colors.size())});
        for (const auto& [label, shift] : {std::pair{"Red", 16}, {"Green", 8}, {"Blue", 0}})
          rows.push_back({label, std::to_string((c.rgb >> shift) & 255)});
      }
      rows.push_back({"Save and use", player_name(g_player)});
      head_of(reply, kReady, int(rows.size()), g_start, 5, draft.name,
              g_busy ? "Saving..." : g_pick_error.empty() ? hint : g_pick_error, list ? "layers" : "paint");
    }
    rows_of(reply, rows, first, count);
    return true;
  }
  if (g_level == kFxPlayers || g_level == kFxParts) {
    std::vector<FxRow> rows;
    if (g_level == kFxPlayers)
      for (unsigned player = 1; player <= 4; ++player) rows.push_back({player_name(player), "", "", ""});
    else
      for (auto& part : player_parts(g_view.target, g_player)) rows.push_back(std::move(part.row));
    const bool players = g_level == kFxPlayers;
    const std::string message = players ? "Choose a player" : player_name(g_player) + " - A: Change";
    head_of(reply, kReady, (int)rows.size(), g_start, 1 | 4, file_label(g_view.target),
            !busy.empty() ? busy : !g_pick_error.empty() ? g_pick_error : message, players ? "players" : kTitleCycle);
    rows_of(reply, rows, first, count);
    return true;
  }
  // Every effect installed: Manage's cards, each marked in use or not (B: the fighters).
  const Page& page = current_locked();
  const auto rows = rows_locked(page);
  const int n = (int)rows.size();
  std::map<std::string, std::string> used;
  for (const auto& a : host::cosmetics::assets())
    if (a.kind == "effect_visual")
      used[a.id] = !a.available ? "Broken" : a.selected ? (a.effect_part.empty() ? "In use" : "Picked") : "Not used";
  std::string message = page.status == kLoading ? "Loading..." : page.message;
  if (page.status == kReady && n > 0) message = thousands(n) + " installed";
  head_of(reply, page.status, n, 0, page.slow ? 16 : 0, "", message, kTitleInstalled);
  count = std::clamp(count, 0, 60);
  for (int i = std::max(first, 0); i < first + count && i < n; ++i) {
    const Card& c = *rows[(size_t)i].card;
    const auto u = used.find(c.asset_id);
    write_gallery_list_row(reply, row_name(c.title), u == used.end() ? "" : u->second,
                           (unsigned)state_locked(c));
  }
  return true;
}

// The install worker's effect jobs.
void run_effect_job(const Job& job) {
  std::string error, target = job.key;
  bool ok = false;
  if (job.fx_player >= 0) {
    ok = host::cosmetics::set_effect_pick(target, job.fx_slot, unsigned(job.fx_player), job.card.asset_id, &error);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (ok) g_republish.emplace_back(target, FileKind::Effect);
    else g_pick_error = error;
    --g_busy;
    return;
  }
  ok = host::cosmetics::set_effect_slot(job.key, job.fx_slot, job.card.asset_id, &error);
  if (!ok) host::log("mods menu: %s of %s not changed: %s", job.fx_slot.c_str(), job.key.c_str(), error.c_str());
  FxView view = make_view(target);
  std::lock_guard<std::mutex> lock(g_mutex);
  if (ok) g_republish.emplace_back(target, FileKind::Effect);
  if (g_busy > 0) --g_busy;
  if (lower(g_view.target) == lower(target)) g_view = std::move(view);
}

}  // namespace menu_internal
}  // namespace host::mods_menu
