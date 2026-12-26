// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace dat_archive {

constexpr uint64_t kMaxNormalizedBytes = 8u * 1024u * 1024u;

// Check an HSD archive and return sorted public and external symbol names. The loose check also
// accepts aligned relocation targets into appended texture data after the symbol tables.
bool archive_names(const std::vector<uint8_t>& bytes, std::vector<std::string>* roots,
                   std::vector<std::string>* refs, std::string* why, bool loose = false);

// Keep strictly readable archives byte-for-byte. For DAT Texture Wizard's layout, grow the data
// block to hold its appended textures and copy the tables after it. Failure leaves bytes unchanged.
bool normalize(std::vector<uint8_t>* bytes);

}  // namespace dat_archive
