// Sole in-process archive reader (`.zip` and `.tar.gz`, no `tar.exe`): validates directory/local
// headers, entry/byte/ratio `Limits`, overlaps, encryption, symlinks, safe/unique names, and CRCs
// before returning bytes (`Zip::read`) or extracting (`Zip::extract`, `extract`). One thread per Zip.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace host::archive {

// The most one archive may hold. An archive past any of these is refused when it is opened.
struct Limits {
  uint32_t max_entries = 4096;
  uint64_t max_entry_bytes = 64ull << 20;     // one entry, unpacked
  uint64_t max_total_bytes = 512ull << 20;    // every entry, unpacked
  // Unpacked size over packed size, for an entry of more than 1 MiB. 0: not checked, only for an
  // archive the caller has already matched to a pinned SHA-256 (its bytes are known).
  uint32_t max_ratio = 250;
};
// A mod the player imports or the Mods menu downloads (cosmetic_mods.h kMaxAssetBytes,
// kMaxArchiveBytes, kMaxArchiveEntries).
inline constexpr Limits kModLimits{4096, 64ull << 20, 512ull << 20, 250};

// One entry of a zip, as its central directory gives it (checked against its local header).
struct Entry {
  std::string name;               // '/' between folders; a folder's own entry ends in '/'
  uint64_t size = 0;              // unpacked
  uint64_t packed = 0;
  uint32_t crc = 0;
  uint16_t method = 0;            // 0 stored, 8 deflate
  uint16_t flags = 0;
  uint64_t data = 0;              // where its data starts in the archive
  bool folder() const { return !name.empty() && name.back() == '/'; }
  // The file name's extension in lower case (".dat"; empty for none), read from the name's bytes: a
  // zip may name its files in a legacy code page, not UTF-8, and std::filesystem's UTF-8 conversion
  // (u8path) throws on such a name. Use this, not a path, to sort entries read in memory.
  std::string extension() const;
};

class Zip {
 public:
  // A zip file, or a zip already in memory (the bytes are kept). False, with the reason in `error`
  // (plain text for a log or the player), when any rule above is broken.
  bool open(const std::filesystem::path& file, const Limits& limits, std::string* error);
  bool open_memory(std::vector<uint8_t> bytes, const Limits& limits, std::string* error);
  const std::vector<Entry>& entries() const { return entries_; }
  // The entry of exactly that name, or null.
  const Entry* find(const std::string& name) const;
  // One entry's bytes, CRC checked. `entry` is one of entries() (or a copy of one).
  bool read(const Entry& entry, std::vector<uint8_t>* out, std::string* error) const;
  // Every entry under `dest`. Names Windows cannot hold as files (reserved device names, a part
  // ending in a dot or a space, < > | or DEL, text that is not UTF-8) are refused first, so nothing is written
  // for such an archive. `unwritable` (optional) gets the file that could not be written.
  bool extract(const std::filesystem::path& dest, std::string* error, std::string* unwritable = nullptr) const;

 private:
  bool parse(uint64_t total, const Limits& limits, std::string* error);
  bool read_at(uint64_t offset, void* out, uint64_t size) const;
  std::filesystem::path file_;
  mutable std::ifstream stream_;   // the open file (open), kept for the reads
  std::vector<uint8_t> memory_;
  bool in_memory_ = false;
  std::vector<Entry> entries_;
};

// A downloaded .zip or .tar.gz (told apart by its first bytes) unpacked under `dest`, by the same
// rules and `limits`. A .tar.gz's links are skipped, never made (the Diet Melee patcher has some).
// False with the reason in `error`; `unwritable` (optional) gets the file that could not be written
// (empty: the archive itself was refused).
bool extract(const std::filesystem::path& archive, const std::filesystem::path& dest, const Limits& limits,
             std::string* error, std::string* unwritable = nullptr);

// A name from an archive that stays inside the folder it would be unpacked to: relative, '/'
// between parts, no drive, colon or backslash, no "." / ".." or empty part, no control characters
// or " * ?, at most 1024 bytes. A folder's own name may end in one '/'. (The same rule the importer
// always had; extract() adds the names Windows cannot hold.)
bool safe_name(const std::string& name);

}  // namespace host::archive
