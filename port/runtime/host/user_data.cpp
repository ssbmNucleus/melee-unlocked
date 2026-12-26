// SPDX-License-Identifier: GPL-2.0-or-later
#include "user_data.h"
#include "product_identity.h"
#include "sysgen_paths.h"
#include "test_env.h"
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#ifndef _WIN32
#include <cerrno>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace host::user_data {
namespace fs = std::filesystem;
namespace {
fs::path agent_override;
fs::path agent_temp;
std::string agent_owner;
constexpr std::string_view temp_prefix = "nucleus-agent-";
constexpr char marker_name[] = ".nucleus-agent-owner";

#ifndef _WIN32
fs::path home() {
  const char* value = std::getenv("HOME");
  return value && *value ? fs::path(value) : fs::path();
}
fs::path xdg_data() {
  const char* value = std::getenv("XDG_DATA_HOME");
  return value && *value ? fs::path(value) : fs::path();
}
#endif

bool inside(const fs::path& path, const fs::path& root) {
  auto part = path.begin();
  for (const auto& component : root) {
    if (component.empty()) break;
    if (part == path.end() || !sysgen::path_detail::same_component(*part, component)) return false;
    ++part;
  }
  return true;
}

fs::path system_temp() {
#ifdef _WIN32
  wchar_t temp[32768] = {};
  const DWORD size = GetTempPathW(DWORD(std::size(temp)), temp);
  if (!size || size >= std::size(temp)) throw std::runtime_error("could not locate the system temp folder");
  return fs::path(temp);
#else
  return fs::temp_directory_path();
#endif
}

fs::path resolve(const fs::path& path, std::string_view source) {
  std::error_code ec;
  auto resolved = sysgen::resolve_ancestors(path, ec, true);
  if (ec) throw AgentPathError("agent: cannot resolve " + std::string(source) + " " + path.u8string() + " (" + ec.message() + ")");
  return resolved;
}

fs::path agent_temp_parent() {
  const auto temp = system_temp();
  require_agent_path(temp, "the system temp folder");
  const auto base = resolve(temp, "the system temp folder");
#ifdef _WIN32
  return base / "nucleus-agent";
#else
  return base / ("nucleus-agent-" + std::to_string(getuid()));
#endif
}

bool plain_entry(const fs::path& path, fs::file_type type) {
#ifdef _WIN32
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
  return bool(attrs & FILE_ATTRIBUTE_DIRECTORY) == (type == fs::file_type::directory);
#else
  std::error_code ec;
  return fs::symlink_status(path, ec).type() == type;
#endif
}

bool owner_exited(int pid) {
#ifdef _WIN32
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
  if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
  const bool exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
  CloseHandle(process);
  return exited;
#else
  return kill(pid, 0) == -1 && errno == ESRCH;
#endif
}

auto process_id() {
#ifdef _WIN32
  return GetCurrentProcessId();
#else
  return getpid();
#endif
}

bool marker_matches(const fs::path& path, const std::string& owner) {
  const auto marker = path / marker_name;
  if (!plain_entry(path, fs::file_type::directory) || !plain_entry(marker, fs::file_type::regular)) return false;
  const std::string expected = owner + '\n';
  std::string contents(expected.size(), '\0');
  std::ifstream input(marker, std::ios::binary);
  return input.read(contents.data(), contents.size()) && contents == expected && input.peek() == EOF;
}

void remove_owned(const fs::path& path, const std::string& owner, bool stale) {
  if (!plain_entry(path, fs::file_type::directory)) return;
  try {
    require_agent_path(path, "the temporary user folder");
  } catch (const AgentPathError& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return;
  }
  if (!marker_matches(path, owner)) return;
  std::error_code ec;
  const auto removed = fs::remove_all(path, ec);
  if (ec) std::fprintf(stderr, "agent: could not remove temporary user folder %s (%s)\n",
                       path.u8string().c_str(), ec.message().c_str());
  else if (removed) std::fprintf(stderr, "agent: removed %stemporary user folder %s\n",
                                stale ? "stale " : "", path.u8string().c_str());
}
}

#ifdef _WIN32
fs::path local_app_data() {
  wchar_t local[32768] = {};
  const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", local, DWORD(std::size(local)));
  return size && size < std::size(local) ? fs::path(local) : fs::path();
}
#endif

void require_agent_path(const fs::path& path, std::string_view source) {
  if (!test_env::agent_copy() || path.empty()) return;
  const auto resolved = resolve(path, source);
  const auto check = [&](const fs::path& root) {
    if (inside(resolved, resolve(root, "player data folder")))
      throw AgentPathError("agent: " + std::string(source) + " points into the player data folder: " + path.u8string());
  };
#ifdef _WIN32
  if (const auto local = local_app_data(); !local.empty()) check(local / product::kDataFolder);
#else
  const auto user_home = home();
  for (const auto& base : {xdg_data(), user_home.empty() ? fs::path() : user_home / ".local/share"}) {
    if (base.empty()) continue;
    for (const char* folder : {product::kDataFolderUnix, "MeleeUnlocked", "melee-unlocked"}) check(base / folder);
  }
  if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache && fs::path(cache).is_absolute())
    check(fs::path(cache) / "melee-unlocked");
  if (!user_home.empty()) check(user_home / ".cache/melee-unlocked");
#ifdef __APPLE__
  if (!user_home.empty()) check(user_home / "Library/Application Support/Melee Unlocked");
#endif
#endif
}

void check_agent_environment_paths() {
  if (!test_env::agent_copy()) return;
  // Check file overrides before starting render, input, or audio threads that consume them.
  for (const char* name : {"MELEE_AUDIO_TRACE", "MELEE_DSP_COEF", "MELEE_SHADER_SEED"})
    if (const char* path = std::getenv(name); path && *path) require_agent_path(path, name);
  for (const char* name : {"MELEE_GAME_DLL", "MELEE_PROFILE_SAMPLES", "MELEE_SIM_TIMES",
                          "MELEE_TEST_ADAPTER_SCRIPT", "MELEE_TEST_PAD_TRACE", "MELEE_TEST_RAM_DUMP",
                          "MELEE_TEST_SHOWN_TRACE", "MELEE_TEST_XINPUT_SCRIPT"})
    if (const char* path = test_env::getenv(name); path && *path) require_agent_path(path, name);
  if (const char* spec = test_env::getenv("MELEE_DIGEST_RAM_DUMP"))
    if (const char* colon = std::strchr(spec, ':')) require_agent_path(colon + 1, "MELEE_DIGEST_RAM_DUMP");
#ifdef _WIN32
  const char* audio_dump = "MELEE_AUDIO_DEVICE_DUMP";
  if (const char* raw = std::getenv(audio_dump); raw && *raw) {
    std::string path(raw);
    if (const auto at = path.find("{pid}"); at != std::string::npos) path.replace(at, 5, std::to_string(process_id()));
    require_agent_path(path, audio_dump);
    require_agent_path(path + ".rate.csv", audio_dump);
  }
#else
  if (const char* raw = test_env::getenv("MELEE_TEST_SHOT")) {
    const std::string spec(raw);
    if (const auto colon = spec.rfind(':'); colon != std::string::npos)
      require_agent_path(spec.substr(0, colon), "MELEE_TEST_SHOT");
  }
#endif
}

void set_agent_dir(const fs::path& path) {
  require_agent_path(path, "--user-dir");
  agent_override = resolve(path, "--user-dir");
}

void clean_stale_agent_dirs() {
  if (!test_env::agent_copy()) return;
  const auto base = agent_temp_parent();
  if (!plain_entry(base, fs::file_type::directory)) return;
  std::error_code ec;
  for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
    const auto path = it->path();
    const auto name = path.filename().u8string();
    if (name.compare(0, temp_prefix.size(), temp_prefix) != 0) continue;
    const std::string owner = name.substr(temp_prefix.size());
    const auto dash = owner.find('-');
    if (dash == std::string::npos || owner.size() - dash - 1 != 32 ||
        owner.find_first_not_of("0123456789abcdef", dash + 1) != std::string::npos) continue;
    int pid = 0;
    const auto parsed = std::from_chars(owner.data(), owner.data() + dash, pid);
    if (parsed.ec == std::errc() && parsed.ptr == owner.data() + dash && pid > 0 && owner_exited(pid))
      remove_owned(path, owner, true);
  }
}

const fs::path& agent_temp_dir() {
  // Called on the launch thread before any service can use the user folder.
  if (!agent_temp.empty()) return agent_temp;
  const auto base = agent_temp_parent();
#ifdef _WIN32
  fs::create_directory(base);
#else
  if (mkdir(base.c_str(), 0700) != 0 && errno != EEXIST)
    throw std::runtime_error("could not create the temporary agent parent " + base.u8string());
#endif
  if (!plain_entry(base, fs::file_type::directory))
    throw std::runtime_error("the temporary agent parent is not a plain directory: " + base.u8string());
  const auto pid = process_id();
  std::random_device random;
  for (int attempt = 0; attempt < 10; ++attempt) {
    std::string owner = std::to_string(pid) + '-';
    for (int i = 0; i < 32; ++i) owner += "0123456789abcdef"[random() & 15];
    const auto candidate = base / (std::string(temp_prefix) + owner);
#ifdef _WIN32
    if (!fs::create_directory(candidate)) continue;
#else
    if (mkdir(candidate.c_str(), 0700) != 0) {
      if (errno == EEXIST) continue;
      break;
    }
#endif
    std::ofstream marker(candidate / marker_name, std::ios::binary);
    marker << owner << '\n';
    marker.close();
    if (!marker) throw std::runtime_error("could not mark temporary agent user folder " + candidate.u8string());
    agent_temp = candidate;
    agent_owner = std::move(owner);
#ifndef _WIN32
    // Standalone self-tests can return before the host has been initialized.
    std::atexit(remove_agent_temp_dir);
#endif
    return agent_temp;
  }
  throw std::runtime_error("could not create a temporary agent user folder");
}

const fs::path& agent_dir() {
  return agent_override.empty() ? agent_temp_dir() : agent_override;
}

bool has_agent_temp_dir() { return !agent_temp.empty(); }

void remove_agent_temp_dir() {
  if (agent_temp.empty()) return;
  remove_owned(agent_temp, agent_owner, false);
  agent_temp.clear();
  agent_owner.clear();
}

fs::path generated_fallback() {
  if (test_env::agent_copy()) return agent_dir();
#ifdef _WIN32
  const auto local = local_app_data();
  return local.empty() ? fs::path() : local / product::kDataFolder / L"User";
#else
  auto base = xdg_data();
  if (!base.is_absolute()) {
    if (home().empty()) return {};
    base = home() / ".local/share";
  }
#ifdef __APPLE__
  return base / "melee-unlocked" / "User";
#else
  return base / "MeleeUnlocked" / "User";
#endif
#endif
}

fs::path downloads_root() {
  if (test_env::agent_copy()) return agent_dir() / "downloads";
#ifdef _WIN32
  auto base = local_app_data();
  if (base.empty()) base = fs::temp_directory_path();
  return base / product::kDataFolder / "downloads";
#else
  auto base = xdg_data();
  if (base.empty() && !home().empty()) base = home() / ".local/share";
  if (base.empty()) base = fs::temp_directory_path();
  return base / product::kDataFolderUnix / "downloads";
#endif
}
}
