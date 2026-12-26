// The structure check (host/model_check.h) over folders of costume and stage files: a verdict per
// file, the totals, and with --census the largest value met per measured key (how the limits were
// sized against the retail disc).
//
//   port_model_check_corpus [--census] [--quiet] (--costumes|--stages) <file or folder>...
//
// In a folder: --costumes takes every .dat/.usd file that holds a "_Share_joint" symbol, --stages
// every .dat/.usd file whose name starts with "Gr". Exit 0 when every file passes, 1 otherwise.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "model_check.h"

namespace fs = std::filesystem;
using host::model_check::Kind;

static std::vector<uint8_t> read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
static std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
static bool holds(const std::vector<uint8_t>& bytes, const char* text) {
  const size_t n = std::strlen(text);
  return std::search(bytes.begin(), bytes.end(), text, text + n) != bytes.end();
}

int main(int argc, char** argv) {
  bool census = false, quiet = false;
  Kind kind = Kind::Costume;
  bool chosen = false;
  std::map<std::string, uint64_t> largest;
  std::map<std::string, int> reasons;
  int files = 0, passed = 0;
  double seconds = 0;
  uint64_t bytes_total = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--census") { census = true; continue; }
    if (arg == "--quiet") { quiet = true; continue; }
    if (arg == "--costumes") { kind = Kind::Costume; chosen = true; continue; }
    if (arg == "--stages") { kind = Kind::Stage; chosen = true; continue; }
    if (!chosen) { std::fprintf(stderr, "say --costumes or --stages before a path\n"); return 2; }
    std::vector<fs::path> paths;
    std::error_code ec;
    const bool folder = fs::is_directory(fs::u8path(arg), ec);
    if (folder) {
      for (const auto& entry : fs::recursive_directory_iterator(fs::u8path(arg), ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string ext = lower(entry.path().extension().string());
        if (ext != ".dat" && ext != ".usd") continue;
        if (kind == Kind::Stage && lower(entry.path().filename().string()).compare(0, 2, "gr") != 0) continue;
        paths.push_back(entry.path());
      }
      std::sort(paths.begin(), paths.end());
    } else {
      paths.push_back(fs::u8path(arg));
    }
    for (const auto& path : paths) {
      const std::vector<uint8_t> bytes = read_file(path);
      if (folder && kind == Kind::Costume && !holds(bytes, "_Share_joint")) continue;
      const auto start = std::chrono::steady_clock::now();
      const auto verdict = host::model_check::check(kind, bytes.data(), bytes.size(), census);
      seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      bytes_total += bytes.size();
      ++files;
      passed += verdict.ok;
      if (!verdict.ok) ++reasons[verdict.reason];
      if (!quiet || !verdict.ok) {
        const std::string facts = std::to_string(verdict.facts.joints) + " joints, " + std::to_string(verdict.facts.meshes) + " meshes, " +
                                  std::to_string(verdict.facts.images) + " images, " + std::to_string(verdict.facts.vertices) + " vertices";
        std::printf("%s\t%s\t%s\n", verdict.ok ? "pass" : "REFUSED", path.filename().string().c_str(),
                    verdict.ok ? facts.c_str() : verdict.reason.c_str());
      }
      for (const auto& entry : verdict.census) {
        uint64_t& slot = largest[entry.first];
        if (entry.first.find('=') != std::string::npos) slot += entry.second; else slot = std::max(slot, entry.second);
      }
    }
  }
  std::printf("%d files, %d pass, %d refused; %.1f MB in %.2f s\n", files, passed, files - passed, bytes_total / 1048576.0, seconds);
  for (const auto& reason : reasons) std::printf("  %d x %s\n", reason.second, reason.first.c_str());
  if (census)
    for (const auto& entry : largest) std::printf("  census %s %llu\n", entry.first.c_str(), (unsigned long long)entry.second);
  return files && passed == files ? 0 : 1;
}
