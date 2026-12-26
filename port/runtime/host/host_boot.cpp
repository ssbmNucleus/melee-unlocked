// Retail disc DOL verification for the Source Port.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host.h"
#include <windows.h>
#include <bcrypt.h>
#include <cstring>

namespace host {

static uint32_t disc_dol_offset() {
  uint8_t hdr[4];
  if (!disc_read(0x420, hdr, 4)) die("cannot read disc DOL offset");
  return ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
}
// True for the retail NTSC 1.02 main.dol (kVanillaDolSize bytes).
bool vanilla_dol_image(const std::vector<uint8_t>& image) {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  uint8_t digest[20];
  const uint8_t expected[20] = {0x08,0xe0,0xbf,0x20,0x13,0x4d,0xfc,0xb2,0x60,0x69,0x96,0x71,0x00,0x45,0x27,0xb2,0xd6,0xbb,0x1a,0x45};
  if (image.size() != kVanillaDolSize) return false;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) < 0)
    die("cannot initialize game-image verification");
  NTSTATUS hash_status = BCryptHash(algorithm, nullptr, 0, (PUCHAR)image.data(), kVanillaDolSize, digest, sizeof digest);
  BCryptCloseAlgorithmProvider(algorithm, 0);
  return hash_status >= 0 && std::memcmp(digest, expected, sizeof digest) == 0;
}
bool disc_has_vanilla_dol() {
  std::vector<uint8_t> image(kVanillaDolSize);
  if (!disc_read(disc_dol_offset(), image.data(), kVanillaDolSize))
    die("this file is not a full Melee disc image. Use a clean, uncompressed Melee NTSC 1.02 ISO (a trimmed or compressed image will not work)");
  return vanilla_dol_image(image);
}

}  // namespace host
