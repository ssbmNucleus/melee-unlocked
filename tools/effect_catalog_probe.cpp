// Built only on request. Use the client's startup, HTTP, gallery and catalog.
#include "startup_phases.h"
#include "host.h"
#include "sha256.h"
#include "mods_menu_internal.h"
#include "mu_menu_parts_wire.h"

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

// One download per card. Keep the verified DATs to replay each part on loopback.
json fetch(const std::string& fighter) {
  open(0, kEffects);
  const auto& names = characters();
  const auto it = std::find(names.begin(), names.end(), fighter);
  require(it != names.end(), "Unknown fighter " + fighter);
  press(roster_row(int(it - names.begin())));
  if (screen().title == "moves") {
    press(0);
    auto choices = screen();
    require(!choices.names.empty() && choices.names.back() == "Get more", "No Get more");
    press(int(choices.names.size()) - 1);
  }
  while (screen().flags & 2) press(-1, 1);
  Page page;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    page = current_locked();
  }
  json posts = json::array();
  for (auto post : page.posts) {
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

json install(int index) {
  require(fx::assets().empty(), "Expected fresh catalog");
  open(0, kEffects);
  press(0);
  require(screen().names.size() == 1, "Expected one loopback post");
  press(0, MU_MENU_PARTS_OPEN);
  const auto parts = screen();
  const int n = int(parts.names.size()) - (!parts.names.empty() && parts.names.back() == "Install");
  require(!n || parts.names.front() != "Try again", parts.message);
  json result = {{"rows", json::array()}};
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
  open(1, kEffects);
  press(0);
  if (!fx::effect_is_shared(a.target_path)) press(0);
  press(0);
  require(screen().names.at(0).find("Standard") != std::string::npos, "Failed to clear pick");
  press(0);
  screen();
  auto pick = fx::effect_pick(a.target_path, a.effect_part, !fx::effect_is_shared(a.target_path));
  require(pick.color == a.id || pick.texture == a.id || pick.model == a.id, "Failed to select part");
  result["target"] = a.target_path;
  result["part"] = a.effect_part;
  result["asset"] = a.id;
  return result;
}

json remove_installed() {
  require(fx::assets().size() == 1, "Expected one installed part");
  open(1, kEffects);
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
    if (task.contains("fighter")) result = fetch(task.at("fighter"));
    else if (task.contains("index")) result = install(task.at("index"));
    else result = remove_installed();
  } catch (const std::exception& e) {
    result = {{"error", e.what()}};
  }
  std::ofstream("result.json") << result.dump(2);
}
void inspect_exit(const StartupContext&, int) {}
}  // namespace app::startup
