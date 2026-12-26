// A stand-in for the SSBM Nucleus site for host tests: a tiny HTTP server on the loopback address
// that answers the routes a test gives it, and a maker of stored zips (the site's export is a small
// zip). Shared by the tests that go through the mod browser's real GET (skin_fetch_test.cpp,
// climbers_install_test.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace test_site {

#ifdef _WIN32
constexpr int send_flags = 0;
#else
constexpr int send_flags = MSG_NOSIGNAL;
#endif

struct Route {
  int code = 200;       // 0 resets the connection before sending headers
  std::string location;
  std::vector<uint8_t> body;
  bool chunked = false;  // body is already framed, including any terminating chunk
};

// A tiny HTTP/1.1 server: one request per connection, routes by the request target.
class StandIn {
 public:
  bool start(const char* address = "127.0.0.1", int first = 42050, int last = 42070) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return false;
    for (int p = first; p < last; ++p) {
      SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
      sockaddr_in a{};
      a.sin_family = AF_INET; a.sin_port = htons((u_short)p);
      inet_pton(AF_INET, address, &a.sin_addr);
      if (bind(s, (sockaddr*)&a, sizeof a) == 0 && listen(s, 8) == 0) { listen_ = s; port_ = p; break; }
      closesocket(s);
    }
    if (listen_ == INVALID_SOCKET) return false;
    thread_ = std::thread([this] { serve(); });
    return true;
  }
  void stop() {
    stopping_ = true;
#ifndef _WIN32
    shutdown(listen_, SD_BOTH);  // closing alone need not wake a blocked accept on Linux
#endif
    closesocket(listen_);
    if (thread_.joinable()) thread_.join();
  }
  int port() const { return port_; }
  int hits() const { return hits_; }
  void route(const std::string& target, Route r) { std::lock_guard<std::mutex> l(m_); routes_[target] = std::move(r); }
  // Whether a request asked for exactly `target` so far; the last request's target.
  bool saw(const std::string& target) {
    std::lock_guard<std::mutex> l(m_);
    for (const auto& t : targets_)
      if (t == target) return true;
    return false;
  }
  std::string last() {
    std::lock_guard<std::mutex> l(m_);
    return targets_.empty() ? std::string() : targets_.back();
  }

 private:
  void serve() {
    while (!stopping_) {
      SOCKET c = accept(listen_, nullptr, nullptr);
      if (c == INVALID_SOCKET) break;
      std::string req;
      char buf[4096];
      while (req.find("\r\n\r\n") == std::string::npos && req.size() < 65536) {
        const int n = recv(c, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, n);
      }
      const size_t sp1 = req.find(' '), sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
      const std::string target = sp2 == std::string::npos ? std::string() : req.substr(sp1 + 1, sp2 - sp1 - 1);
      ++hits_;
      Route r;
      {
        std::lock_guard<std::mutex> l(m_);
        targets_.push_back(target);
        const auto it = routes_.find(target);
        if (it != routes_.end()) r = it->second;
        else r.code = 404;
      }
      if (r.code == 0) {
        const linger reset{1, 0};
        setsockopt(c, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof reset);
        closesocket(c);
        continue;
      }
      std::string head = "HTTP/1.1 " + std::to_string(r.code) +
                         (r.code == 200 ? " OK" : r.code == 302 ? " Found" : r.code == 400 ? " Bad Request" : " Not Found");
      head += r.chunked ? "\r\nTransfer-Encoding: chunked" : "\r\nContent-Length: " + std::to_string(r.body.size());
      head += "\r\nConnection: close\r\n";
      if (!r.location.empty()) head += "Location: " + r.location + "\r\n";
      head += "\r\n";
      send(c, head.data(), (int)head.size(), send_flags);
      for (size_t off = 0; off < r.body.size();) {
        const int n = send(c, (const char*)r.body.data() + off, (int)std::min<size_t>(65536, r.body.size() - off), send_flags);
        if (n <= 0) break;   // the client stopped reading (the size cap)
        off += (size_t)n;
      }
      shutdown(c, SD_SEND);
      closesocket(c);
    }
  }
  SOCKET listen_ = INVALID_SOCKET;
  int port_ = 0;
  std::atomic<int> hits_{0};
  std::atomic<bool> stopping_{false};
  std::thread thread_;
  std::mutex m_;
  std::map<std::string, Route> routes_;
  std::vector<std::string> targets_;
};

// A port in the range with nothing listening on it.
inline int free_port(int avoid) {
  for (int p = 42070; p < 42090; ++p) {
    if (p == avoid) continue;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET; a.sin_port = htons((u_short)p);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    const bool ok = bind(s, (sockaddr*)&a, sizeof a) == 0;
    closesocket(s);
    if (ok) return p;
  }
  return 0;
}

inline uint32_t crc32_of(const std::vector<uint8_t>& b) {
  uint32_t c = 0xFFFFFFFFu;
  for (const uint8_t byte : b) {
    c ^= byte;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

// A zip of stored (not compressed) files, as the site's export is a small zip.
inline std::vector<uint8_t> stored_zip(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) {
  std::vector<uint8_t> out, central;
  const auto u16 = [](std::vector<uint8_t>& v, uint32_t x) { v.push_back((uint8_t)x); v.push_back((uint8_t)(x >> 8)); };
  const auto u32 = [&](std::vector<uint8_t>& v, uint32_t x) { u16(v, x & 0xFFFF); u16(v, x >> 16); };
  for (const auto& [name, data] : files) {
    const uint32_t offset = (uint32_t)out.size(), crc = crc32_of(data), size = (uint32_t)data.size();
    u32(out, 0x04034b50); u16(out, 20); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0x21);
    u32(out, crc); u32(out, size); u32(out, size); u16(out, (uint32_t)name.size()); u16(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), data.begin(), data.end());
    u32(central, 0x02014b50); u16(central, 20); u16(central, 20); u16(central, 0); u16(central, 0); u16(central, 0);
    u16(central, 0x21); u32(central, crc); u32(central, size); u32(central, size); u16(central, (uint32_t)name.size());
    u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0); u32(central, 0); u32(central, offset);
    central.insert(central.end(), name.begin(), name.end());
  }
  const uint32_t at = (uint32_t)out.size();
  out.insert(out.end(), central.begin(), central.end());
  u32(out, 0x06054b50); u16(out, 0); u16(out, 0); u16(out, (uint32_t)files.size()); u16(out, (uint32_t)files.size());
  u32(out, (uint32_t)central.size()); u32(out, at); u16(out, 0);
  return out;
}

}  // namespace test_site
