// Particles Gallery navigation and the per-player Manage picker.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_slots.h"
#include "mods_menu_internal.h"
#include "../abi/mu_effect_grid.h"
#include <set>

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

struct FxRow {
  std::string name, right, slot, id;
};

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
  for (const auto& a : host::cosmetics::assets()) {
    if (a.kind != "effect_visual" || !a.available) continue;
    v.names[a.id] = a.name;
  }
  return v;
}

enum Level { kFxNone, kFxGrid, kFxMoves, kFxInstalled, kFxParts, kFxFolders, kFxCreate, kFxLayers, kFxPaint };
int g_level = kFxNone;
int g_start = 0;           // the row the next list built starts on
bool g_from_more = false;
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

// Common and menu effects still have a single Everyone choice.
std::vector<PartChoice> shared_parts(const std::string& target) {
  using namespace host::cosmetics;
  std::map<std::string, std::vector<AssetInfo>> parts;
  for (const auto& asset : assets())
    if (asset.target_path == target && !asset.effect_part.empty()) parts[asset.effect_part].push_back(asset);
  std::vector<PartChoice> rows;
  for (const auto& [name, installed] : parts) {
    const auto pick = effect_pick(target, name, 0);
    const auto& id = !pick.color.empty() ? pick.color : !pick.texture.empty() ? pick.texture : pick.model;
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
  return rows;
}

// Legacy whole-file effects cycle through installed sources and Standard.
std::vector<FxRow> source_rows(const FxView& v, int move) {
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
  return rows;
}

// Manage: the files with effects installed that have moves, in roster order.
std::vector<std::string> files_installed() {
  std::vector<std::pair<int, std::string>> found;
  for (const auto& a : host::cosmetics::assets()) {
    if (a.kind != "effect_visual") continue;
    if (!a.effect_part.empty() && !host::cosmetics::effect_is_shared(a.target_path)) continue;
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
void queue_set_locked(const std::string& target, const std::string& slot, const std::string& id, int player = -1) {
  Job job;
  job.kind = Job::kEffectSet;
  job.fx_player = player;
  job.key = target;
  job.fx_slot = slot;
  job.card.asset_id = id;
  g_pick_error.clear();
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
namespace fx = host::cosmetics;
struct Option {
  std::string id, title;
  FxCell cell{};
};
struct Move {
  std::string target, name;
  std::vector<Option> options{{"", "Standard"}};
  int picks[FX_COLUMNS]{};
};
static struct {
  std::vector<int> order;
  std::vector<Move> moves;
  int fighter, move, column, first, choice;
  bool empty, editing, manage;
  unsigned revision;
} grid;

static bool belongs(const fx::AssetInfo& a, int f) {
  return !a.effect_part.empty() && (a.target_path == file_of_filter(f) || a.target_path == article_file(f) ||
         (a.target_path == "PlNn.dat" && file_of_filter(f) == "EfIcData.dat"));
}

template<size_t N> static void label(char (&out)[N], const std::string& name) {
  const auto text = drawable(name, N - 1);
  std::copy(text.begin(), text.end(), out);
}

static void open_grid(int fighter) {
  const auto catalog = fx::assets();
  grid.order.clear();
  for (int f : roster_filters()) if (f) grid.order.push_back(f);
  std::vector<int> installed(characters().size());
  for (int f : grid.order)
    for (const auto& a : catalog) if (belongs(a, f)) ++installed[f];
  std::stable_sort(grid.order.begin(), grid.order.end(), [&](int a, int b) { return installed[a] > installed[b]; });
  if (!fighter) fighter = grid.order.front();
  grid.fighter = fighter;
  grid.move = grid.first = 0;
  grid.empty = true;
  grid.editing = false;
  grid.moves.clear();
  const auto bank = file_of_filter(fighter), own = article_file(fighter);
  const auto add = [&](const std::string& file, const std::string& name) -> Move& {
    for (auto& m : grid.moves) if (m.target == file && m.name == name) return m;
    return grid.moves.emplace_back(Move{file, name});
  };
  for (const auto& [file, name] : editor_moves) if (file == own) add(file, name);
  for (const auto& name : slots::table_slots(bank)) add(bank, name);
  for (const auto& a : catalog) {
    if (!belongs(a, fighter)) continue;
    auto& m = add(a.target_path, a.effect_part);
    if (!a.available) continue;
    grid.empty = false;
    Option o{a.id, a.name};
    auto short_name = drawable(a.name, 160);
    const auto prefix = characters()[fighter] + " " + m.name + " ";
    if (short_name.rfind(prefix, 0) == 0) short_name = m.name.substr(m.name.rfind(' ') + 1) + "-" + short_name.substr(prefix.size());
    short_name.resize(std::min(short_name.find(' '), short_name.size()));
    label(o.cell.label, short_name.empty() ? m.name : short_name);
    const auto sample = fx::effect_sample(a.id);
    for (int i = 0; i < 3; ++i) o.cell.rgb[i] = uint8_t(sample.rgb >> (16 - i * 8));
    o.cell.shareable = sample.shareable;
    m.options.push_back(std::move(o));
  }
  // A move can have a bank and an article. Don't show an empty duplicate.
  std::set<std::string> filled;
  for (const auto& m : grid.moves) if (m.options.size() > 1) filled.insert(m.name);
  auto& rows = grid.moves;
  rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& m) {
    return m.options.size() == 1 && filled.count(m.name);
  }), rows.end());
  std::stable_partition(rows.begin(), rows.end(), [](const auto& m) { return m.options.size() > 1; });
  if (rows.empty()) add(own, "All effects");
  for (auto& m : rows) {
    for (int c = 0; c < FX_COLUMNS; ++c) {
      const auto pick = fx::effect_pick(m.target, m.name, c + 1);
      for (int j = 1; j < int(m.options.size()); ++j) {
        const auto& id = m.options[j].id;
        if (id == pick.color || id == pick.texture || id == pick.model) m.picks[c] = j;
      }
    }
    m.options.push_back({"", "Get more"});
  }
  ++grid.revision;
  g_filter = g_last_fighter = fighter;
  g_picking = true;
  g_level = kFxGrid;
}

static int selected(const Move& m, int c) {
  return grid.editing && &m == &grid.moves[grid.move] && c == grid.column ? grid.choice : m.picks[c];
}

static int grid_action(int action) {
  auto& m = grid.moves[grid.move];
  const int n = int(m.options.size());
  if (action == FX_CANCEL) {
    if (grid.editing) grid.editing = false;
    else if (grid.manage) return 0;
    else g_level = kFxNone;
  } else if (!grid.editing && action == FX_MANAGE) {
    g_mode = 1;
    g_files = files_installed();
    g_level = kFxNone;
    g_start = int(g_files.size());
  } else if (!grid.editing && (action == FX_PREV || action == FX_NEXT)) {
    const auto& order = grid.order;
    const int at = int(std::find(order.begin(), order.end(), grid.fighter) - order.begin());
    const int count = int(order.size());
    open_grid(order[(at + count + (action == FX_NEXT ? 1 : -1)) % count]);
  } else if (action == FX_CHOOSE && (grid.empty || (grid.editing && grid.choice == n - 1))) {
    grid.editing = false;
    g_mode = 0;
    g_level = kFxNone;
    g_picking = false;
    g_from_more = true;
    g_page = g_pack = g_pack_page = 0;
    g_more = -1;
    host::log("mods menu: get more for %s", characters()[g_filter].c_str());
  } else if (grid.empty) return 0;
  else if (action == FX_CHOOSE && !grid.editing) {
    grid.editing = true;
    grid.choice = m.picks[grid.column];
  } else if (action == FX_CHOOSE || (action == FX_RESET && !grid.editing)) {
    const int choice = action == FX_RESET ? 0 : grid.choice;
    if (g_blocked.load() || g_busy) return 0;
    if (m.options.size() > 2) {
      queue_set_locked(m.target, m.name, m.options[choice].id, grid.column + 1);
      m.picks[grid.column] = choice;
    }
    grid.editing = false;
  } else if (action == FX_LEFT || action == FX_RIGHT) {
    const int d = action == FX_LEFT ? -1 : 1;
    if (grid.editing) grid.choice = (grid.choice + d + n) % n;
    else grid.column = (grid.column + d + FX_COLUMNS) % FX_COLUMNS;
  } else if (!grid.editing && (action == FX_UP || action == FX_DOWN)) {
    const int count = int(grid.moves.size());
    grid.move = (grid.move + count + (action == FX_UP ? -1 : 1)) % count;
  } else return 0;
  return 1;
}

static int words(const std::string& text) {
  return int(!text.empty()) + int(std::count(text.begin(), text.end(), ' '));
}

static void grid_picture(std::vector<uint8_t>& reply) {
  FxGrid out{};
  label(out.fighter, fighter_label(characters()[grid.fighter]));
  const auto& focus = grid.moves[grid.move];
  const int pick = selected(focus, grid.column);
  label(out.title, grid.empty ? "Get more" : focus.options[pick].title);
  out.empty = grid.empty;
  out.column = uint8_t(grid.column);
  out.more = grid.empty || pick + 1 == int(focus.options.size());
  out.editing = grid.editing;
  out.beam = focus.name == "Laser" || focus.name == "Blaster model";
  // Keep the active row visible even with a full set of five picks per move.
  const int total = int(grid.moves.size());
  int budget = (grid.empty ? 18 - 6 : grid.editing ? 38 - 6 : 42 - 8) - 5 - words(out.fighter) - std::min<int>(FX_TITLE_WORDS, words(out.title));
  grid.first = std::clamp(grid.first, std::max(0, grid.move - FX_ROWS + 1), grid.move);
  for (;;) {
    int left = budget;
    out.count = 0;
    for (int i = grid.first; i < total && out.count < FX_ROWS; ++i) {
      const auto& m = grid.moves[i];
      FxLine line{};
      const bool duplicate = std::any_of(grid.moves.begin(), grid.moves.end(), [&](const auto& other) {
        return other.name == m.name && other.target != m.target;
      });
      label(line.name, duplicate && m.target.rfind("Ef", 0) == 0 ? m.name + " FX" : m.name);
      left -= words(line.name);
      for (int c = 0; c < FX_COLUMNS; ++c) {
        line.cells[c] = m.options[selected(m, c)].cell;
        if (*line.cells[c].label) --left;
      }
      if (left < 0 && out.count) break;
      out.lines[out.count++] = line;
    }
    if (grid.first + out.count > grid.move) break;
    ++grid.first;
  }
  out.row = uint8_t(grid.move - grid.first);
  out.above = grid.first > 0;
  out.below = grid.first + out.count < total;
  if (grid.editing) {
    const int n = int(focus.options.size());
    const int first = std::clamp(pick - FX_SWATCHES / 2, 0, std::max(0, n - FX_SWATCHES));
    out.choice = uint8_t(pick - first);
    for (int i = first; i < n && out.options < FX_SWATCHES; ++i) {
      auto& chip = out.swatches[out.options++];
      chip = focus.options[i].cell;
      if (i == n - 1) chip.label[0] = '+';
    }
  }
  const auto* data = reinterpret_cast<const uint8_t*>(&out);
  reply.assign(data, data + sizeof(out));
}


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
  if (g_category != kEffects) return false;
  const bool overview = g_level == kFxGrid;
  if (overview && row == FX_GRID_PICTURE) { grid_picture(reply); return true; }
  if (overview && row == 0) {
    const auto& m = grid.moves[grid.move];
    const auto& option = m.options[selected(m, grid.column)];
    const auto move = m.name == "Blaster model" ? "Laser" : m.name == "Falco Phantasm" ? "Fox Illusion" : m.name;
    auto it = std::find(editor_moves.begin(), editor_moves.end(), std::make_pair(m.target, move));
    // Article variants of a bank move can still play the plain move.
    if (it == editor_moves.end())
      it = std::find(editor_moves.begin(), editor_moves.end(), std::make_pair(file_of_filter(grid.fighter), move));
    if (it == editor_moves.end()) return false;
    draft = slots::ColorDraft::open(it - editor_moves.begin());
    if (draft.target == m.target && draft.name == m.name && !option.id.empty()) fx::effect_sample(option.id, &draft.bytes);
    solo = false;
    selected_layer = shade = 0;
  } else if (!overview && g_level != kFxPaint && g_level != kFxLayers) return false;
  if (draft.bytes.empty()) return false;
  if (row == 1 && !solo) {
    Card card;
    card.character = overview ? characters()[grid.fighter] : folders[folder].name;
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
  const size_t n = overview ? 0 : list ? visible_layers() * 4 : std::min<size_t>(16, layer.colors.size() - first);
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
constexpr const char* kTitleFiles = "files";
constexpr const char* kTitleCycle = "cycle";
constexpr const char* kTitleInstalled = "All installed";

// The player can leave the checklist before its worker finishes.
void effects_installed_locked() {
  if (g_category != kEffects) return;
  if (g_mode == 1 && g_level == kFxNone) g_files = files_installed();
  if (g_level == kFxGrid) open_grid(grid.empty && grid.manage ? 0 : grid.fighter);
}

bool effects_open_locked() {
  folders.clear();
  g_level = kFxNone;
  g_from_more = false;
  g_start = 0;
  g_pick_error.clear();
  if (g_category != kEffects) return false;
  editor_moves = slots::ColorDraft::choices();
  grid = {};
  grid.manage = g_mode == 1;
  if (!grid.manage) return false;
  open_grid(0);
  return true;
}

int effects_change_locked(int op, int row) {
  if (g_category != kEffects) return -1;
  if (g_level == kFxGrid) return op == 10 ? grid_action(FX_CANCEL) : op == 9 && grid_action(row);
  if (g_mode == 0) {
    if (g_picking && op == 9 && row > 0 && row < int(roster_filters().size())) {
      open_grid(roster_filters()[row]);
      return 1;
    }
    if (g_from_more && !g_pack && op == 10) {
      g_from_more = false;
      g_query.clear();
      g_query_id = 0;
      if (!g_filter && !grid.manage) return -1;
      g_mode = grid.manage;
      open_grid(g_filter ? g_filter : grid.fighter);
      return 1;
    }
    return -1;
  }
  if (g_level == kFxNone && op == 10) {
    g_mode = grid.manage;
    open_grid(grid.fighter);
    return 1;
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
    g_player = 0;
    if (fx::effect_is_shared(target) && !shared_parts(target).empty()) {
      g_view = {};
      g_view.target = target;
      g_level = kFxParts;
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
  if (g_level == kFxParts) {
    if (op != 9 || row < 0 || g_blocked.load() || g_busy > 0) return 0;
    const auto parts = shared_parts(g_view.target);
    if (row >= (int)parts.size()) return 0;
    const auto& part = parts[(size_t)row];
    auto next = std::find(part.choices.begin(), part.choices.end(), part.row.id);
    if (next == part.choices.end() || ++next == part.choices.end()) next = part.choices.begin();
    if (*next == part.row.id) return 0;
    g_start = row;
    queue_set_locked(g_view.target, part.row.slot, *next, int(g_player));
    return 1;
  }
  // A fighter's moves: A steps a move to its next effect, then Standard, then its first again.
  const auto rows = move_rows(g_view);
  if (op != 9 || row < 0 || row >= (int)rows.size() || g_blocked.load() || g_busy > 0) return 0;
  const FxRow& r = rows[(size_t)row];
  const auto sources = source_rows(g_view, row);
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
  if (g_level == kFxGrid) {
    write_gallery_list_head(reply, kReady, 10, 0, grid.revision, 5, characters()[grid.fighter], busy,
                            grid.manage ? "grid" : "browse-grid");
    for (int i = std::max(first, 0); i < first + count && i < 10; ++i)
      write_gallery_list_row(reply, i < int(grid.moves.size()) ? grid.moves[i].name : "", "", 0);
    return true;
  }
  if (g_mode == 0) return false;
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
    head_of(reply, kReady, (int)rows.size(), g_start, 5, "", "Manage",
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
               "A: Part   L R: Colors or page " + std::to_string(page / per_page + 1) + " of " +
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
  if (g_level == kFxParts) {
    std::vector<FxRow> rows;
    for (auto& part : shared_parts(g_view.target)) rows.push_back(std::move(part.row));
    head_of(reply, kReady, int(rows.size()), g_start, 5, file_label(g_view.target),
            !busy.empty() ? busy : !g_pick_error.empty() ? g_pick_error : "Everyone - A: Change", kTitleCycle);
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
    if (job.fx_player >= 1 && g_category == kEffects && g_level == kFxGrid) {
      // L/R may have rebuilt the grid while this write was pending.
      for (auto& m : grid.moves) {
        if (m.target != target || m.name != job.fx_slot) continue;
        if (!ok) { open_grid(grid.fighter); break; }
        for (int j = 0; j + 1 < int(m.options.size()); ++j)
          if (m.options[j].id == job.card.asset_id && m.picks[job.fx_player - 1] != j) {
            m.picks[job.fx_player - 1] = j;
            ++grid.revision;
          }
      }
    }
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
