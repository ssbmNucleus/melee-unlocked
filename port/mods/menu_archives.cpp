// Installed menu archives, their validation and their mounted-disc reference.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_archives.h"
#include "dat_archive_normalize.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>

#include "http_client.h"

#include "nlohmann/json.hpp"

namespace host::menu_mods {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

std::mutex g_mutex;
const MuContentServices* g_services = nullptr;
std::atomic<uint64_t> g_generation{0};
fs::path g_root;
bool g_configured = false;
std::vector<Installed> g_installed;
std::map<std::string, std::vector<uint8_t>> g_install_bases;
std::set<std::string> g_logged;   // "served" lines said once per mod and outcome

std::string lower(std::string s) {
  for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
  return s;
}

std::string base_of(const std::string& path) {
  const size_t at = path.find_last_of("/\\");
  return at == std::string::npos ? path : path.substr(at + 1);
}

bool read_file(const fs::path& path, std::vector<uint8_t>* out, uint64_t limit) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || size > limit) return false;
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out->resize((size_t)size);
  in.read((char*)out->data(), (std::streamsize)size);
  return (uint64_t)in.gcount() == size;
}

bool write_atomic(const fs::path& path, const void* data, size_t size, std::string* error) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  const fs::path staged = path.parent_path() / (path.filename().wstring() + L".new");
  {
    std::ofstream out(staged, std::ios::binary | std::ios::trunc);
    out.write((const char*)data, (std::streamsize)size);
    out.close();
    if (!out) {
      fs::remove(staged, ec);
      if (error) *error = "Could not write the menu file.";
      return false;
    }
  }
  fs::rename(staged, path, ec);
  if (ec) {
    fs::remove(staged, ec);
    if (error) *error = "Could not keep the menu file.";
    return false;
  }
  return true;
}

fs::path dat_path(const std::string& id) { return g_root / fs::u8path(id + ".dat"); }
fs::path backup_path(const std::string& id) { return g_root / fs::u8path(id + ".dat.previous"); }
fs::path part_path(const Installed& mod) { return g_root / fs::u8path(mod.id + "-" + mod.sha256 + ".part"); }

bool matches_digest(const Installed& mod, const std::vector<uint8_t>& data) {
  return mod.sha256 == host::http::sha256_hex(data.data(), data.size());
}

// The manifest is the commit point. If a previous DAT survived an interrupted commit,
// the manifest's digest identifies the committed copy. A legacy manifest predates the swap.
fs::path committed_dat_locked(const Installed& mod) {
  const auto dat = dat_path(mod.id);
  const auto backup = backup_path(mod.id);
  std::error_code ec;
  if (!fs::is_regular_file(backup, ec)) return dat;
  std::vector<uint8_t> data;
  if (!mod.sha256.empty() && read_file(dat, &data, kMaxBytes) && matches_digest(mod, data)) {
    fs::remove(backup, ec);
    return dat;
  }
  fs::rename(backup, dat, ec);
  return ec ? backup : dat;
}

json to_json(const Installed& m) {
  return json{{"id", m.id},         {"target", m.target},     {"name", m.name},       {"creator", m.creator},
              {"author", m.author}, {"description", m.description}, {"file_name", m.file_name},
              {"mod_id", m.mod_id}, {"file_id", m.file_id}, {"downloads", m.downloads}, {"size", m.size},
              {"sha256", m.sha256}, {"part", part_key(m.part)}};
}

std::string text_of(const json& j, const char* key, size_t max) {
  const auto it = j.find(key);
  if (it == j.end() || !it->is_string()) return {};
  std::string s = it->get<std::string>();
  return s.size() > max ? s.substr(0, max) : s;
}

int int_of(const json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() && it->is_number_integer() ? (int)std::max<int64_t>(0, std::min<int64_t>(it->get<int64_t>(), 2000000000)) : 0;
}

bool id_ok(const std::string& id) {
  if (id.size() < 2 || id.size() > 12 || id[0] != 'm') return false;
  return std::all_of(id.begin() + 1, id.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
}

void load_locked() {
  g_installed.clear();
  std::ifstream in(g_root / L"installed.json", std::ios::binary);
  if (!in) return;
  json doc = json::parse(in, nullptr, false);
  if (!doc.is_object() || !doc.contains("mods") || !doc["mods"].is_array()) {
    log("menu mods: installed.json is not readable; no menu mod this run");
    return;
  }
  for (const auto& j : doc["mods"]) {
    if (!j.is_object()) continue;
    Installed m;
    m.id = text_of(j, "id", 40);
    m.target = text_of(j, "target", 32);
    const auto kind = text_of(j, "part", 24);
    m.part = part_kind(kind);
    if (kind.empty()) {
      if (!id_ok(m.id) || std::find(targets().begin(), targets().end(), m.target) == targets().end()) continue;
    } else {
      const auto prefix = kind + "-";
      if (m.part == PartKind{} || m.target != part_target(m.part) || m.id.rfind(prefix, 0) != 0 ||
          !id_ok(m.id.substr(prefix.size()))) continue;
    }
    m.name = text_of(j, "name", 120);
    m.creator = text_of(j, "creator", 100);
    m.author = text_of(j, "author", 100);
    m.description = text_of(j, "description", 500);
    m.file_name = text_of(j, "file_name", 260);
    m.mod_id = int_of(j, "mod_id");
    m.file_id = int_of(j, "file_id");
    m.downloads = int_of(j, "downloads");
    m.size = (uint64_t)int_of(j, "size");
    m.sha256 = text_of(j, "sha256", 64);
    if (m.part != PartKind{} && (m.sha256.size() != 64 || m.sha256.find_first_not_of("0123456789abcdef") != std::string::npos))
      continue;
    std::error_code ec;
    const fs::path picture = g_root / fs::u8path(m.id + ".png");
    if (fs::is_regular_file(picture, ec)) m.picture = picture.u8string();
    // One per file: a second for a file already taken is left out (the list was edited by hand).
    if (std::any_of(g_installed.begin(), g_installed.end(), [&](const Installed& o) {
          return (o.target == m.target && o.part == m.part) || o.id == m.id;
        }))
      continue;
    if (m.part == PartKind{}) committed_dat_locked(m);
    g_installed.push_back(std::move(m));
  }
}

bool save_locked(const std::vector<Installed>& installed, std::string* error) {
  json mods = json::array();
  for (const auto& m : installed) mods.push_back(to_json(m));
  const std::string text = json{{"mods", mods}}.dump(2) + "\n";
  return write_atomic(g_root / L"installed.json", text.data(), text.size(), error);
}

}  // namespace

const std::vector<std::string>& targets() {
  static const std::vector<std::string> list{"MnSlChr.usd"};
  return list;
}

const std::vector<std::string>& menu_screens() {
  static const std::vector<std::string> list{"MnSlChr.usd", "MnSlMap.usd", "MnMaAll.usd"};
  return list;
}

std::string kind_of(const std::string& file_name) {
  const std::string b = lower(base_of(file_name));
  const bool dat = b.size() > 4 && (b.compare(b.size() - 4, 4, ".dat") == 0 || b.compare(b.size() - 4, 4, ".usd") == 0);
  if (!dat) return {};
  if (b.find("mnslchr") != std::string::npos) return "Character select screen";
  if (b.find("mnslmap") != std::string::npos) return "Stage select screen";
  if (b.find("mnmaall") != std::string::npos) return "Main menu";
  if (b.find("gmpause") != std::string::npos) return "Pause screen";
  if (b.rfind("ifall", 0) == 0) return "HUD font";
  return {};
}

std::string target_of(const std::string& file_name) {
  return kind_of(file_name) == "Character select screen" ? "MnSlChr.usd" : std::string();
}

std::string part_screen_of(const std::string& file_name) {
  const auto kind = kind_of(file_name);
  if (kind == "Stage select screen") return "MnSlMap.usd";
  if (kind == "Main menu") return "MnMaAll.usd";
  return target_of(file_name);
}

std::string unsupported_reason(const std::string& file_name) {
  const std::string kind = kind_of(file_name);
  if (kind.empty()) return "Not a menu screen file.";
  if (kind == "Stage select screen") return "Stage select screens are not supported yet.";
  if (kind == "Main menu") return "Choose menu parts to install this file.";
  if (kind == "Pause screen" || kind == "HUD font") return "The match reads this file: not supported.";
  return {};
}

bool normalize(std::vector<uint8_t>* bytes) { return dat_archive::normalize(bytes); }

bool check(const std::string& target, const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& retail,
           std::string* why) {
  if (std::find(targets().begin(), targets().end(), target) == targets().end()) {
    if (why) *why = "Not a menu file this game takes.";
    return false;
  }
  return check_screen(target, bytes, retail, why);
}

bool check_screen(const std::string& target, const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& retail,
                  std::string* why) {
  std::string local;
  if (!why) why = &local;
  if (bytes.size() > kMaxBytes) {
    *why = "The file is larger than a menu screen's (" + std::to_string(bytes.size() / 1024) + " KB).";
    return false;
  }
  std::vector<std::string> roots, refs, retail_roots, retail_refs;
  if (!dat_archive::archive_names(bytes, &roots, &refs, why)) return false;
  if (retail.empty() || !dat_archive::archive_names(retail, &retail_roots, &retail_refs, nullptr)) {
    *why = "The disc's own " + target + " could not be read to compare.";
    return false;
  }
  if (roots != retail_roots || refs != retail_refs) {
    *why = "It is not a " + target + " (its symbols are another file's).";
    return false;
  }
  return true;
}

void configure(const std::string& settings_path, const MuContentServices* services) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_services = services;
  fs::path parent = fs::u8path(settings_path).parent_path();
  if (parent.empty()) parent = fs::current_path();
  g_root = parent / kDataDirectory;
  g_configured = true;
  g_install_bases.clear();
  g_logged.clear();
  load_locked();
  ++g_generation;
  if (!g_installed.empty()) log("menu mods: %zu installed", g_installed.size());
}

void log(const char* format, ...) {
  if (!g_services) return;
  char line[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(line, sizeof line, format, args);
  va_end(args);
  g_services->log_line(g_services->ctx, line);
}

int32_t read_reference(const std::string& target, std::vector<uint8_t>* retail) {
  if (!g_services) return MU_CONTENT_MISSING;
  uint32_t size = 0;
  auto result = g_services->read_mounted(g_services->ctx, target.c_str(), nullptr, 0, &size);
  if (result != MU_CONTENT_OK || !size || size > kMaxBytes) return result;
  retail->resize(size);
  result = g_services->read_mounted(g_services->ctx, target.c_str(), retail->data(), size, &size);
  if (result != MU_CONTENT_OK) retail->clear();
  return result;
}

uint64_t generation() { return g_generation.load(); }

void remember_install_base(const std::string& target, std::vector<uint8_t> active) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_install_bases.insert_or_assign(target, std::move(active));
}

std::vector<Installed> list() {
  std::lock_guard<std::mutex> lock(g_mutex);
  auto out = g_installed;
  std::sort(out.begin(), out.end(), [](const Installed& a, const Installed& b) { return a.name < b.name; });
  return out;
}

bool installed_for(const std::string& target, Installed* out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (const auto& m : g_installed)
    if (m.target == target && m.part == PartKind{}) {
      if (out) *out = m;
      return true;
    }
  return false;
}

bool install(const Installed& info, const std::vector<uint8_t>& as_sent, const std::vector<uint8_t>& retail,
             const std::string& picture_png, std::string* error, std::string* replaced) {
  std::string why;
  std::vector<uint8_t> bytes = as_sent;
  if (bytes.size() > kMaxBytes) {
    if (error) *error = "The file is larger than a menu screen's (" + std::to_string(bytes.size() / 1024) + " KB).";
    return false;
  }
  if (normalize(&bytes) && bytes.size() != as_sent.size())
    log("menu mods: card %d: its textures past its data were moved inside it (%zu -> %zu bytes)", info.file_id,
              as_sent.size(), bytes.size());
  if (!check(info.target, bytes, retail, &why)) {
    if (error) *error = why;
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_configured) {
    if (error) *error = "Menu mods are not set up this run.";
    return false;
  }
  Installed m = info;
  m.id = "m" + std::to_string(info.file_id);
  m.size = bytes.size();
  m.sha256 = host::http::sha256_hex(bytes.data(), bytes.size());
  if (!id_ok(m.id)) {
    if (error) *error = "The card has no id.";
    return false;
  }
  m.picture.clear();
  auto next = g_installed;
  std::string old_name, old_id;
  for (auto it = next.begin(); it != next.end();) {
    if ((it->target == m.target && it->part == PartKind{}) || it->id == m.id) {
      if (it->id != m.id) { old_name = it->name; old_id = it->id; }
      it = next.erase(it);
    } else {
      ++it;
    }
  }
  next.push_back(m);
  const auto prior = std::find_if(g_installed.begin(), g_installed.end(),
                                  [&](const Installed& item) { return item.id == m.id; });
  const auto dat = dat_path(m.id);
  const auto backup = backup_path(m.id);
  std::error_code ec;
  bool backed_up = false;
  if (prior != g_installed.end() && committed_dat_locked(*prior) != dat) {
    if (error) *error = "Could not keep the menu file.";
    return false;
  }
  if (prior != g_installed.end() && fs::is_regular_file(dat, ec)) {
    std::vector<uint8_t> previous;
    if (!read_file(dat, &previous, kMaxBytes) ||
        !write_atomic(backup, previous.data(), previous.size(), error)) {
      if (error) *error = "Could not keep the menu file.";
      return false;
    }
    backed_up = true;
  }
  if (!write_atomic(dat, bytes.data(), bytes.size(), error)) {
    if (backed_up) fs::remove(backup, ec);
    return false;
  }
  if (!save_locked(next, error)) {
    if (backed_up) fs::rename(backup, dat, ec);
    return false;
  }
  g_installed.swap(next);
  fs::remove(backup, ec);
  if (!picture_png.empty() &&
      write_atomic(g_root / fs::u8path(m.id + ".png"), picture_png.data(), picture_png.size(), nullptr))
    g_installed.back().picture = (g_root / fs::u8path(m.id + ".png")).u8string();
  if (!old_id.empty()) {
    fs::remove(dat_path(old_id), ec);
    fs::remove(backup_path(old_id), ec);
    fs::remove(g_root / fs::u8path(old_id + ".png"), ec);
  }
  if (replaced) *replaced = old_name;
  ++g_generation;
  log("menu mods: %s installed for %s (%zu bytes, sha256 %s)%s%s", m.id.c_str(), m.target.c_str(), bytes.size(),
            m.sha256.substr(0, 16).c_str(), old_name.empty() ? "" : ", in place of ", old_name.c_str());
  return true;
}

bool remove(const std::string& id, std::string* error, std::string* target) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto it = std::find_if(g_installed.begin(), g_installed.end(), [&](const Installed& m) { return m.id == id; });
  if (it == g_installed.end()) {
    if (error) *error = "It is not installed.";
    return false;
  }
  const Installed gone = *it;
  auto next = g_installed;
  next.erase(next.begin() + (it - g_installed.begin()));
  if (!save_locked(next, error)) return false;
  g_installed.swap(next);
  std::error_code ec;
  if (gone.part != PartKind{}) {
    fs::remove(part_path(gone), ec);
  } else {
    fs::remove(dat_path(gone.id), ec);
    fs::remove(backup_path(gone.id), ec);
  }
  fs::remove(g_root / fs::u8path(gone.id + ".png"), ec);
  if (target) *target = gone.target;
  ++g_generation;
  log("menu mods: %s (%s) removed; %s is the disc's again", gone.id.c_str(), gone.name.c_str(), gone.target.c_str());
  return true;
}

bool install_parts(const Installed& info, const std::vector<Part>& parts, std::string* error) {
  const auto file_id = "m" + std::to_string(info.file_id);
  if (!id_ok(file_id) || parts.empty()) {
    if (error) *error = "There are no menu parts to install.";
    return false;
  }
  std::vector<uint8_t> composite;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_install_bases.find(info.target);
    if (found != g_install_bases.end()) composite = found->second;
  }
  if (composite.empty() && (read_reference(info.target, &composite) != MU_CONTENT_OK || composite.empty())) {
    if (error) *error = "The game disc could not be read. Try again.";
    return false;
  }
  for (const auto& part : parts) {
    if (part.kind == PartKind{} || part.bytes.empty() || part.bytes.size() > kMaxBytes ||
        info.target != part_target(part.kind)) {
      if (error) *error = "This menu part could not be read.";
      return false;
    }
    if (!apply_part(part, &composite, error)) return false;
  }

  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_configured) return false;
  auto next = g_installed;
  std::vector<fs::path> stale;
  for (const auto& part : parts) {
    Installed mod = info;
    mod.part = part.kind;
    mod.id = std::string(part_key(part.kind)) + "-" + file_id;
    mod.size = part.bytes.size();
    mod.sha256 = host::http::sha256_hex(part.bytes.data(), part.bytes.size());
    const auto path = part_path(mod);
    const auto previous = std::find_if(next.begin(), next.end(), [&](const Installed& entry) {
      return entry.part == part.kind;
    });
    if (previous != next.end()) {
      if (part_path(*previous) != path) stale.push_back(part_path(*previous));
      next.erase(previous);
    }
    // A content-addressed file can be staged without invalidating the current manifest.
    if (!write_atomic(path, part.bytes.data(), part.bytes.size(), error)) return false;
    next.push_back(std::move(mod));
  }
  if (!save_locked(next, error)) return false;
  g_installed.swap(next);
  ++g_generation;
  for (const auto& path : stale) {
    std::error_code ec;
    fs::remove(path, ec);
  }
  return true;
}

std::vector<StoredPart> installed_parts(const std::string& target) {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::vector<StoredPart> parts;
  for (const auto& mod : g_installed) {
    if (mod.target != target || mod.part == PartKind{}) continue;
    Part part{mod.part, {}};
    if (!read_file(part_path(mod), &part.bytes, kMaxBytes) ||
        part.bytes.size() != mod.size || !matches_digest(mod, part.bytes)) part.bytes.clear();
    parts.push_back({mod, std::move(part)});
  }
  return parts;
}

void report_part(const Installed& mod, const std::string& error) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto installed = std::find_if(g_installed.begin(), g_installed.end(), [&](const Installed& item) {
    return item.id == mod.id && item.sha256 == mod.sha256;
  });
  if (installed == g_installed.end()) return;
  installed->broken = !error.empty();
  if (!installed->broken) {
    log("menu mods: applied %s on %s", part_name(mod.part), mod.target.c_str());
  } else if (g_logged.insert(mod.id + "-" + mod.sha256).second) {
    log("menu mods: %s (%s) is broken; using default %s: %s", mod.id.c_str(), mod.name.c_str(),
        part_name(mod.part), error.c_str());
  }
}

std::optional<Candidate> candidate_for(const std::string& target, const std::string& checked_key) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto it = std::find_if(g_installed.begin(), g_installed.end(),
                               [&](const Installed& item) { return item.target == target && item.part == PartKind{}; });
  if (it == g_installed.end()) return checked_key.empty() ? std::nullopt : std::optional{Candidate{}};
  std::string key = it->id + "/" + it->sha256;
  if (key == checked_key) return std::nullopt;
  Candidate candidate{*it, std::move(key), std::nullopt};
  std::vector<uint8_t> data;
  if (read_file(committed_dat_locked(*it), &data, kMaxBytes)) candidate.bytes = std::move(data);
  return candidate;
}

bool validate(const std::string& target, const Candidate& candidate, const std::vector<uint8_t>& retail) {
  const Installed& m = candidate.mod;
  std::string why;
  if (!candidate.bytes) why = "its file is missing or too large";
  else if (!m.sha256.empty() && !matches_digest(m, *candidate.bytes))
    why = "its file changed since it was installed";
  else check(target, *candidate.bytes, retail, &why);
  const bool ok = why.empty();
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_logged.insert(m.id + (ok ? "+" : "-") + m.sha256).second) {
    if (ok) log("menu mods: %s serves %s (%s, %zu bytes)", target.c_str(), m.id.c_str(), m.name.c_str(), candidate.bytes->size());
    else log("menu mods: %s (%s) not served, the disc's %s instead: %s", m.id.c_str(), m.name.c_str(),
             target.c_str(), why.c_str());
  }
  return ok;
}

bool served(const std::string& target, const std::vector<uint8_t>& retail, std::vector<uint8_t>* bytes,
            std::string* name) {
  auto candidate = candidate_for(target, "");
  if (!candidate || !validate(target, *candidate, retail)) return false;
  if (name) *name = candidate->mod.name;
  *bytes = std::move(*candidate->bytes);
  return true;
}

}  // namespace host::menu_mods
