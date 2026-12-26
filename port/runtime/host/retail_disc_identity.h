// Compare an ISO's game content with retail NTSC 1.02.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "gc_content_sha1.h"
#include <windows.h>
#include <bcrypt.h>

namespace host {
namespace retail_disc_detail {
class Hasher {
 public:
  explicit Hasher(LPCWSTR algorithm) {
    if (BCryptOpenAlgorithmProvider(&alg_, algorithm, nullptr, 0) < 0) { alg_ = nullptr; return; }
    DWORD size = 0, got = 0;
    if (BCryptGetProperty(alg_, BCRYPT_OBJECT_LENGTH, (PUCHAR)&size, sizeof size, &got, 0) < 0) return;
    object_.resize(size);
    if (BCryptCreateHash(alg_, &hash_, object_.data(), size, nullptr, 0, 0) < 0) hash_ = nullptr;
  }
  ~Hasher() {
    if (hash_) BCryptDestroyHash(hash_);
    if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
  }
  Hasher(const Hasher&) = delete;
  Hasher& operator=(const Hasher&) = delete;
  void update(const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (hash_ && size) {
      const ULONG n = (ULONG)std::min<size_t>(size, 1u << 30);
      if (BCryptHashData(hash_, const_cast<PUCHAR>(p), n, 0) < 0) { BCryptDestroyHash(hash_); hash_ = nullptr; return; }
      p += n; size -= n;
    }
  }
  void update(const std::string& text) { update(text.data(), text.size()); }
  std::string hex() {
    if (!hash_) return {};
    DWORD length = 0, got = 0;
    if (BCryptGetProperty(alg_, BCRYPT_HASH_LENGTH, (PUCHAR)&length, sizeof length, &got, 0) < 0 || length > 64) return {};
    uint8_t digest[64];
    const bool ok = BCryptFinishHash(hash_, digest, length, 0) >= 0;
    BCryptDestroyHash(hash_); hash_ = nullptr;
    if (!ok) return {};
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (DWORD i = 0; i < length; ++i) { out += digits[digest[i] >> 4]; out += digits[digest[i] & 15]; }
    return out;
  }
 private:
  BCRYPT_ALG_HANDLE alg_ = nullptr;
  BCRYPT_HASH_HANDLE hash_ = nullptr;
  std::vector<uint8_t> object_;
};
}  // namespace retail_disc_detail

inline bool is_retail_disc(const std::filesystem::path& path) {
  return gc_content_sha1(path, [] { return retail_disc_detail::Hasher(BCRYPT_SHA1_ALGORITHM); }) ==
         "4852be98b97acd8def716d11a5b781f24f9fcfab";
}
}  // namespace host
