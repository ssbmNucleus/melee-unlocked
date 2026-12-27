// Built only on request. Use the client's startup, HTTP, gallery and catalog.
#include "startup_phases.h"
#include "host.h"
#include "sha256.h"
#include "mods_menu_internal.h"
#include "mu_menu_parts_wire.h"
#include "mu_effect_grid.h"
#include <future>

namespace app::startup {
namespace {
using namespace host::mods_menu;
using namespace host::mods_menu::menu_internal;
namespace fx = host::cosmetics;
namespace browser = host::mod_browser;
using namespace std::chrono_literals;

void require(bool ok, const std::string& why) {
  if (!ok) throw std::runtime_error(why);
}

struct Screen {
  std::string title, message;
  std::vector<std::string> names, marks;
  unsigned flags;
};

Screen screen() {
  for (;;) {
    Screen s;
    std::vector<uint8_t> bytes;
    list(0, 60, bytes);
    auto p = bytes.data();
    s.flags = muw_mod_browser_gallery_list_rx_flags(p);
    s.message = (const char*)muw_mod_browser_gallery_list_rx_message(p);
    const auto status = muw_mod_browser_gallery_list_rx_status(p);
    require(status != kError && !(s.flags & 128), s.message);
    if (status == kLoading || (s.flags & 64) || s.message == "Changing...") {
      std::this_thread::sleep_for(20ms);
      continue;
    }
    s.title = (const char*)muw_mod_browser_gallery_list_rx_title(p);
    const unsigned n = muw_mod_browser_gallery_list_rx_cards(p);
    for (unsigned i = 0; i < n; ++i) {
      if (i && i % 60 == 0) {
        list(i, 60, bytes);
        p = bytes.data();
      }
      s.names.emplace_back((const char*)muw_mod_browser_gallery_list_rx_rows_name(p, i % 60));
      s.marks.emplace_back((const char*)muw_mod_browser_gallery_list_rx_rows_right(p, i % 60));
    }
    return s;
  }
}

void press(int row, int op = 9) {
  require(change(op, row), "Rejected menu action " + std::to_string(op) + "/" + std::to_string(row));
}

FxGrid grid_page() {
  screen();
  std::vector<uint8_t> bytes;
  picture(FX_GRID_PICTURE, bytes);
  FxGrid grid;
  require(bytes.size() == sizeof(grid), "Expected Particles grid");
  std::memcpy(&grid, bytes.data(), sizeof(grid));
  return grid;
}

void get_more() {
  auto page = grid_page();
  if (!page.empty) {
    press(FX_CHOOSE);
    for (size_t i = 0; i <= fx::assets().size() + 1 && std::string(grid_page().title) != "Get more"; ++i)
      press(FX_RIGHT);
    require(std::string(grid_page().title) == "Get more", "Get more in picker");
  }
  press(FX_CHOOSE);
}

void browse(const std::string& fighter) {
  open(0, kEffects);
  const auto& names = characters();
  const auto it = std::find(names.begin(), names.end(), fighter);
  require(it != names.end(), "Unknown fighter " + fighter);
  press(roster_row(int(it - names.begin())));
}

// One download per card. Keep the verified DATs to replay each part on loopback.
json fetch(const std::string& fighter, const std::vector<int>& wanted) {
  browse(fighter);
  get_more();
  while (screen().flags & 2) press(-1, 1);
  Page page;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    page = current_locked();
  }
  json posts = json::array();
  for (auto post : page.posts) {
    if (!wanted.empty() && std::find(wanted.begin(), wanted.end(), post.mod_id) == wanted.end()) continue;
    if (post.count > 1) {
      const auto key = pack_key(kEffects, 0, post.mod_id);
      std::this_thread::sleep_for(2500ms);
      fetch_pack(key);
      std::lock_guard<std::mutex> lock(g_mutex);
      require(g_pack_lists.at(key).status == kReady, "Incomplete pack");
      post = g_pack_lists.at(key).post;
    }
    json files = json::array();
    for (const auto& c : post.cards) {
      const auto cached = std::to_string(c.file_id) + ".dat";
      if (fs::exists(cached)) {
        std::ifstream input(cached, std::ios::binary);
        std::vector<uint8_t> data(std::istreambuf_iterator<char>(input), {});
        if (c.size == int64_t(data.size()) && !c.sha256.empty() && host::sha256_hex(data.data(), data.size()) == c.sha256) {
          files.push_back({{"id", c.file_id}, {"name", c.file_name}, {"path", cached}});
          continue;
        }
      }
      std::this_thread::sleep_for(2500ms);
      std::vector<fx::EffectFile> dats;
      browser::CardKind kind;
      kind.kind = browser::CardKind::kEffect;
      kind.effect_files = &dats;
      const auto result = c.download_url.empty()
          ? browser::install_export(c.mod_id, c.file_id, c.export_url, c.file_name, {}, c.sha256, kind)
          : browser::install_file(c.mod_id, c.file_id, c.download_url, c.file_name, {}, c.sha256, c.size, kind);
      if (!result.ok) files.push_back({{"id", c.file_id}, {"error", result.message}});
      for (const auto& file : dats) {
        auto path = std::to_string(c.file_id) + "-" + std::to_string(files.size()) + ".dat";
        std::ofstream out(path, std::ios::binary);
        out.write((const char*)file.bytes.data(), file.bytes.size());
        require(bool(out), "Cannot save DAT");
        files.push_back({{"id", c.file_id}, {"name", file.name}, {"path", path}});
      }
    }
    posts.push_back({{"id", post.mod_id}, {"title", post.title}, {"files", files}});
  }
  return {{"total", page.total}, {"posts", posts}};
}

json install(int index, const std::string& fighter, bool early) {
  require(fx::assets().empty(), "Expected fresh catalog");
  if (fighter.empty()) {
    open(0, kEffects);
    press(0);
  } else {
    browse(fighter);
    require(grid_page().empty, "An unmodified fighter has a single Get more button");
    get_more();
  }
  require(screen().names.size() == 1, "Expected one loopback post");
  press(0, MU_MENU_PARTS_OPEN);
  const auto parts = screen();
  const int n = int(parts.names.size()) - (!parts.names.empty() && parts.names.back() == "Install");
  require(!n || parts.names.front() != "Try again", parts.message);
  json result = {{"rows", json::array()}, {"message", parts.message}};
  if (!n) result["rows"].push_back({{"name", "Post"}, {"mark", "Empty"}, {"reason", parts.message}});
  for (int i = 0; i < n; ++i) {
    std::string reason;
    if (parts.marks[i] != "-") {
      press(i, MU_MENU_PARTS_PICK);
      reason = screen().message;
    }
    result["rows"].push_back({{"name", parts.names[i]}, {"mark", parts.marks[i]}, {"reason", reason}});
  }
  if (index < 0) return result;
  require(index < n && parts.marks[index] == "-", "Not selectable");
  if (early) {
    // Hold the install until the player has already opened Manage.
    std::promise<void> release;
    Job delay;
    delay.kind = Job::kMenuParts;
    delay.menu_parts = [gate = release.get_future().share()] { gate.wait(); };
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      queue_install_locked(std::move(delay));
    }
    press(index, MU_MENU_PARTS_PICK);
    press(n, MU_MENU_PARTS_PICK);
    require(screen().message == "Installing checked parts...", "Busy checklist still invites edits");
    press(-1, MU_MENU_PARTS_BACK);
    open(1, kEffects);
    const auto before = grid_page();
    release.set_value();
    while (take_republish().empty()) std::this_thread::sleep_for(20ms);
    require(fx::assets().size() == 1, "Expected one saved part after leaving the checklist");
    const auto after = grid_page();
    require(before.empty && (!after.empty || fx::effect_is_shared(fx::assets().front().target_path)),
            "Manage stayed stale after install");
    press(FX_MANAGE);
    const auto files = screen().names;
    if (fx::effect_is_shared(fx::assets().front().target_path)) require(files.size() == 3, "Missing shared archive");
    const auto choose = [](const char* label) {
      const auto rows = screen().names;
      const auto it = std::find(rows.begin(), rows.end(), label);
      require(it != rows.end(), label);
      press(int(it - rows.begin()));
    };
    choose("Create effect");
    choose("Captain Falcon");
    choose("Falcon Punch");
    press(0, 3);
    const auto colors = screen();
    require(colors.marks.at(0) == "Ice" && colors.message == "A: Part L R: Colors or page 1 of 2",
            "All changes colors without turning the page: " + colors.message);
    press(1, 3);
    require(screen().message == "A: Part L R: Colors or page 2 of 2", "R on Bird turns the page");
    return {{"files", files}};
  }
  for (int pass = 0; pass < 2; ++pass) {
    if (pass) press(index, MU_MENU_PARTS_PICK);
    press(index, MU_MENU_PARTS_PICK);
    press(n, MU_MENU_PARTS_PICK);
    auto after = screen();
    while (!after.marks.empty() && after.marks.back() == "Installing") {
      std::this_thread::sleep_for(20ms);
      after = screen();
    }
    require(!after.marks.empty() && after.marks.back() == "Installed", after.message);
    require(fx::assets().size() == 1, "Install did not leave exactly one asset");
  }
  const auto a = fx::assets().front();
  require(a.available && a.selected, "Unavailable or not picked");
  if (!fighter.empty()) {
    press(-1, MU_MENU_PARTS_BACK);
    press(-1, 10);
    result["returned"] = screen().names;
  }
  open(1, kEffects);
  const bool shared = fx::effect_is_shared(a.target_path);
  if (shared) {
    press(FX_MANAGE);
    press(0);
    press(0);
    require(screen().names.at(0).find("Standard") != std::string::npos, "Failed to clear Everyone");
    press(0);
    screen();
  } else {
    const auto saved = grid_page();
    require(!saved.empty && saved.lines[0].name == a.effect_part && saved.title == drawable(a.name, sizeof(saved.title) - 1),
            "Missing part or saved title on Manage");
    press(FX_RESET);
    require(std::string(grid_page().title) == "Standard", "Failed to clear P1");
    press(FX_CHOOSE);
    press(FX_RIGHT);
    press(FX_CHOOSE);
    require(grid_page().title == drawable(a.name, sizeof(saved.title) - 1), "Failed to reselect part");
  }
  const auto pick = fx::effect_pick(a.target_path, a.effect_part, !shared);
  require(pick.color == a.id || pick.texture == a.id || pick.model == a.id, "Failed to select part");
  if (!fighter.empty() && !shared) {
    browse(fighter);
    require(screen().title == "browse-grid", "Expected grid for " + fighter);
    require(result["returned"] == screen().names, "Going back after Install showed a stale list");
    const auto saved = grid_page();
    require(saved.lines[0].name == a.effect_part && saved.title == drawable(a.name, sizeof(saved.title) - 1), "Missing Browse part");
    result["sources"] = screen().names;
    press(FX_CHOOSE);
    press(FX_LEFT);
    press(FX_CHOOSE);
    auto reset = grid_page();
    require(!reset.lines[0].cells[0].label[0] && fx::effect_pick(a.target_path, a.effect_part, 1) == fx::EffectPick{},
            "P1 should return to Standard");
    for (unsigned i = 1; i < FX_COLUMNS; ++i)
      require(fx::effect_pick(a.target_path, a.effect_part, i + 1) == pick &&
              !std::memcmp(&saved.lines[0].cells[i], &reset.lines[0].cells[i], sizeof(FxCell)), "Only P1 should change");
    press(FX_CHOOSE);
    press(FX_RIGHT);
    press(FX_CHOOSE);
    grid_page();
    require(fx::effect_pick(a.target_path, a.effect_part, 1) == pick, "Browse did not reselect the part");
    press(FX_CHOOSE);
    press(FX_LEFT);
    press(FX_CANCEL);
    auto restored = grid_page();
    require(!std::memcmp(&saved, &restored, sizeof(saved)), "Cancel should return to the same grid");
  }
  result["target"] = a.target_path;
  result["part"] = a.effect_part;
  result["asset"] = a.id;
  return result;
}

json remove_installed() {
  require(fx::assets().size() == 1, "Expected one installed part");
  open(1, kEffects);
  press(FX_MANAGE);
  press(int(screen().names.size()) - 1);
  require(screen().names.size() == 1 && action(0), "Could not remove");
  while (!fx::assets().empty()) std::this_thread::sleep_for(20ms);
  return {{"removed", true}};
}

}  // namespace
void inspect_options(const StartupOptions& opt) {
  json result;
  try {
    require(opt.hidden && host::disc_open(host::options.iso), "Missing hidden client or disc");
    fx::configure(opt.gfx.settings_path);
    const auto task = json::parse(std::ifstream("task.json"));
    require(task.value("live", false) || browser::api_address().find("http://127.0.0.1:") == 0, "Expected loopback");
    if (task.contains("fighter")) result = fetch(task.at("fighter"), task.value("posts", std::vector<int>{}));
    else if (task.contains("index")) result = install(task.at("index"), task.value("browse", ""), task.value("early", false));
    else result = remove_installed();
  } catch (const std::exception& e) {
    result = {{"error", e.what()}};
  }
  std::ofstream("result.json") << result.dump(2);
}
void inspect_exit(const StartupContext&, int) {}
}  // namespace app::startup
