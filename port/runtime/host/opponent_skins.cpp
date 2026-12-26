// Opponents' skins online, the receiving machine's half (opponent_skins.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "opponent_skins.h"
#include "release_scope.h"
#include "../abi/mu_effect_draw.h"
#include "archive_unpack.h"
#include "cosmetic_mods.h"
#include "costume_served_form.h"
#include "costume_slots.h"
#include "host_disc.h"
#include "host_log.h"
#include "sha256.h"
#include "p2p_state.h"
#include "retail_costume_hashes.h"
#include "roster.h"
#include "skin_fetch.h"
#include "test_env.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace host::skins {
namespace {
namespace fs = std::filesystem;
namespace wire = slippi::skin_wire;
using host::cosmetics::EffectDrawPart;
using host::cosmetics::EffectParts;

constexpr int kPorts = 4;
constexpr uint32_t kMaxCostumeBytes = 32u << 20;   // one costume file out of a download

std::atomic<int> g_scope{(int)kDefaultScope};   // "opponentskins": 0 off, 1 everywhere, 2 Direct and Teams only
std::atomic<int (*)()> g_mode_probe{nullptr};   // the session's online mode (set_mode_probe)

// The local player's port and pick in the session (local_payload), -1 before the first pick.
std::atomic<int> g_local_port{-1};

// served_costume's answers per port, and the served forms this machine built itself (the test hook,
// its own skin, the retail file), by "<source>|<slot>"; a null entry is a refusal, kept so it is
// logged once. Under g_served_mutex.
using Bytes = std::shared_ptr<const std::vector<uint8_t>>;
struct Answer {
  std::string slot;
  Bytes bytes;
  std::string voice_asset;
  host::cosmetics::VoicePack voice[2];
};
std::mutex g_served_mutex;
Answer g_answer[kPorts];
std::map<std::string, Bytes> g_built;
// An opponent's skin in another costume of its fighter (a Teams color): its served forms by slot, for
// the pick of generation g_recolor_generation[port] (a newer pick starts the port's afresh).
std::map<std::string, Bytes> g_recolored[kPorts];
uint64_t g_recolor_generation[kPorts] = {};
// The pick whose opponent skin served_costume last handed each port's fighter (its main file: Nana's
// or Sheik's file leaves it alone), 0 none: worn_stock answers only for that pick.
uint64_t g_worn_generation[kPorts] = {};

constexpr int kStockSide = 24;   // the HUD's stock icon (shim/mu_css_skins.c), as costume_slots.h's

struct Job {
  int port = 0;
  uint64_t generation = 0;
  uint8_t character = 0, costume = 0;
  wire::Record record;
  bool stock = false;   // the ready skin's stock icon, after every port's skin
  std::vector<wire::Effect> effects;
};

struct PeerEffects {
  int fighter = -1;
  uint64_t generation = 0;
  std::vector<wire::Effect> refs;
  std::shared_ptr<const EffectParts> ready;
  size_t bytes = 0;
  bool working = false;
  std::shared_ptr<const EffectParts> direct;
};
std::mutex g_mutex;   // everything below
std::condition_variable g_changed;   // a port's entry changed, or a job was queued
PortSkin g_ports[kPorts];
wire::Record g_records[kPorts];
PeerEffects g_effects[kPorts];
uint64_t g_generation[kPorts] = {};
std::deque<Job> g_jobs;
bool g_worker = false;

bool same_file(const wire::FileRef& a, const wire::FileRef& b) {
  return a.mod_id == b.mod_id && a.file_id == b.file_id && a.sha256 == b.sha256;
}

bool same_skin(const wire::Record& a, const wire::Record& b) {
  return a.port == b.port && a.character == b.character && a.costume == b.costume &&
         a.voice == b.voice && a.partner_voice == b.partner_voice &&
         same_file(a.file, b.file) && a.has_partner == b.has_partner &&
         (!a.has_partner || same_file(a.partner, b.partner));
}

std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool read_file(const fs::path& path, uint64_t limit, std::vector<uint8_t>* out) {
  std::error_code ec;
  const uint64_t size = fs::file_size(path, ec);
  if (ec || size > limit) return false;
  std::ifstream in(path, std::ios::binary);
  out->resize((size_t)size);
  return in && (!size || in.read((char*)out->data(), (std::streamsize)size));
}

// One file of a two-file pick, or the pick's own: fetched, taken out of its download, served form.
struct FileResult {
  bool ok = false;
  std::shared_ptr<const std::vector<uint8_t>> bytes;
  std::string summary;   // or the reason
  std::shared_ptr<const std::vector<uint8_t>> source;   // ok: the costume file it was made from
  bool read_failed = false;
  host::cosmetics::VoicePack voice[2];
};
FileResult serve_one(const wire::FileRef& file, const std::string& slot, const wire::Sha256& voice) {
  FileResult r;
  std::vector<uint8_t> retail;
  std::string why;
  if (!retail_reference(slot, &retail, &why, &r.read_failed)) {
    r.summary = why;
    if (!r.read_failed) return r;
    // Keep the verified download ready for the next game load, which only retries the disc read.
  }
  const std::string sha = wire::hex(file.sha256);
  const std::string voice_hash = wire::detail::zero(voice) ? std::string() : wire::hex(voice);
  const Fetched fetched = fetch_skin(file.mod_id, file.file_id, sha, false, voice_hash);
  if (!fetched.ok) { r.summary = "fetch: " + fetched.reason; return r; }
  // Only the costume file of the pick: the listed file itself must be one costume file of the pick's
  // fighter (the partner file: of the partner's). An archive, a file of another kind, or a costume of
  // another fighter is refused before anything else reads it.
  if (!pick_costume_file(fetched.bytes, slot, &why)) { r.summary = why; return r; }
  if (!fetched.voice.empty()) {
    for (int language = 0; language < 2; language++)
      r.voice[language] = host::cosmetics::peer_costume_voice(fetched.voice, slot, voice_hash, language != 0);
  }
  if (r.read_failed) {
    r.source = std::make_shared<const std::vector<uint8_t>>(fetched.bytes);
    return r;
  }
  const ServedForm served = costume_served_form(retail, fetched.bytes, slot, peer_skin_policy());
  if (!served.ok) { r.summary = "served form: " + served.reason; return r; }
  r.ok = true;
  r.bytes = std::make_shared<const std::vector<uint8_t>>(served.bytes);
  r.source = std::make_shared<const std::vector<uint8_t>>(fetched.bytes);
  r.summary = std::string(fetched.from_cache ? "cached" : "fetched") + ", made for " +
              (served.source_slot.empty() ? std::string("?") : served.source_slot) + ", " + served.reason;
  return r;
}

void finish(const Job& job, PortSkin result) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_generation[job.port] != job.generation) return;   // a newer pick, or reset(): thrown away
  // A ready skin's stock icon is fetched next, behind any port's skin still queued.
  if (result.state == PortState::kReady && result.stock_state == PortState::kWorking) {
    Job stock = job;
    stock.stock = true;
    g_jobs.push_back(stock);
  }
  g_ports[job.port] = std::move(result);
  g_changed.notify_all();
}

// The ready skin's own stock icon (skin_fetch.h fetch_stock_icon), as the HUD's 24x24 texture. Never
// changes the skin: whatever happens here, the port keeps it, and only the icon is the retail one.
void run_stock(const Job& job) {
  const auto start = std::chrono::steady_clock::now();
  PortState state = PortState::kRefused;
  Bytes pixels;
  std::string why;
  try {
    const StockIcon icon = fetch_stock_icon(job.record.file.mod_id, job.record.file.file_id, wire::hex(job.record.file.sha256));
    why = icon.reason;
    if (icon.ok) {
      std::vector<uint8_t> texture = host::roster::console_picture(icon.path, kStockSide, kStockSide);
      if (texture.size() == (size_t)kStockSide * kStockSide * 4) {
        state = PortState::kReady;
        pixels = std::make_shared<const std::vector<uint8_t>>(std::move(texture));
      } else {
        why = "its stock icon could not be read (" + icon.reason + ")";
      }
    } else if (icon.none) {
      state = PortState::kNone;
    }
  } catch (const std::exception& e) {
    state = PortState::kRefused;
    why = std::string("an error while reading its stock icon (") + e.what() + ")";
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    PortSkin& p = g_ports[job.port];
    if (g_generation[job.port] != job.generation || p.state != PortState::kReady) return;   // a newer pick
    p.stock_state = state;
    p.stock = pixels;
  }
  const long long ms =
      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  host::log("opponent skins: port %d: mod %u file %u: its stock icon %s in %lld ms: %s", job.port, job.record.file.mod_id,
            job.record.file.file_id,
            state == PortState::kReady ? "ready" : state == PortState::kNone ? "none (the retail icon)" : "refused (the retail icon)",
            ms, why.c_str());
}

void run(const Job& job) {
  const auto start = std::chrono::steady_clock::now();
  PortSkin out;
  out.character = job.character;
  out.costume = job.costume;
  out.generation = job.generation;
  out.slot = host::cosmetics::costume_slot_file(job.character, job.costume);
  out.partner_slot = job.record.has_partner ? partner_slot(job.character, job.costume) : std::string();
  const auto refuse = [&](const std::string& why) {
    out.state = PortState::kRefused;
    out.reason = why;
    host::log("opponent skins: port %d: mod %u file %u for %s refused: %s", job.port, job.record.file.mod_id,
              job.record.file.file_id, out.slot.empty() ? "?" : out.slot.c_str(), why.c_str());
    finish(job, out);
  };
  if (job.record.character != job.character || job.record.costume != job.costume) {
    refuse("named character " + std::to_string(job.record.character) + " costume " + std::to_string(job.record.costume) +
           ", the pick is character " + std::to_string(job.character) + " costume " + std::to_string(job.costume));
    return;
  }
  if (out.slot.empty()) { refuse("the game has no such costume"); return; }
  const FileResult main = serve_one(job.record.file, out.slot, job.record.voice);
  if (!main.ok && !main.read_failed) { refuse(main.summary); return; }
  out.state = main.ok ? PortState::kReady : PortState::kRetryRead;
  if (main.ok) out.stock_state = PortState::kWorking;   // its stock icon next (finish queues it)
  out.bytes = main.bytes;
  out.source = main.source;
  std::copy_n(main.voice, 2, out.voice);
  out.reason = main.summary;
  if (job.record.has_partner) {
    const FileResult partner = out.partner_slot.empty() ? FileResult{false, nullptr, "no partner slot", nullptr}
                                                        : serve_one(job.record.partner, out.partner_slot, job.record.partner_voice);
    if (partner.ok || partner.read_failed) {
      out.partner_bytes = partner.bytes;
      out.partner_source = partner.source;
      std::copy_n(partner.voice, 2, out.partner_voice);
      out.retry_partner = partner.read_failed;
    }
    host::log("opponent skins: port %d: partner %s: %s%s", job.port, out.partner_slot.c_str(),
              partner.ok ? "ready, " : partner.read_failed ? "will retry: " : "refused (its retail costume is served): ",
              partner.summary.c_str());
  }
  if (!main.ok) {
    host::log("opponent skins: port %d: will retry %s on load: %s", job.port, out.slot.c_str(), out.reason.c_str());
    finish(job, std::move(out));
    return;
  }
  const long long ms =
      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  host::log("opponent skins: port %d: mod %u file %u ready for %s in %lld ms (%zu bytes): %s", job.port,
            job.record.file.mod_id, job.record.file.file_id, out.slot.c_str(), ms, out.bytes->size(), out.reason.c_str());
  finish(job, out);
}

// The worker already fetched and checked the costume. A load retries just its retail reference.
PortSkin retry_read(int port, const std::string& slot) {
  const PortSkin previous = port_skin(port);
  bool partner = false;
  if (previous.character < 0 ||
      costume_of_slot((uint8_t)previous.character, slot, !previous.partner_slot.empty(), &partner) < 0 ||
      !(partner ? previous.retry_partner : previous.state == PortState::kRetryRead)) return previous;
  const auto& source = partner ? previous.partner_source : previous.source;
  const auto& target = partner ? previous.partner_slot : previous.slot;
  if (!source) {
    // The first job could not obtain the download either. Queue again without waiting in a load.
    std::lock_guard<std::mutex> lock(g_mutex);
    auto& current = g_ports[port];
    if (current.generation == previous.generation &&
        (current.state == PortState::kRetryRead || current.retry_partner)) {
      current.state = PortState::kWorking;
      current.retry_partner = false;
      g_jobs.push_back({port, current.generation, (uint8_t)current.character, (uint8_t)current.costume, g_records[port]});
      g_changed.notify_all();
    }
    return current;
  }
  std::vector<uint8_t> retail;
  std::string why;
  bool failed = false;
  const bool found = retail_reference(target, &retail, &why, &failed);
  if (failed) return previous;
  ServedForm form;
  if (found) form = costume_served_form(retail, *source, target, peer_skin_policy());
  Bytes bytes;
  if (form.ok) bytes = std::make_shared<const std::vector<uint8_t>>(std::move(form.bytes));
  std::lock_guard<std::mutex> lock(g_mutex);
  auto& current = g_ports[port];
  if (current.generation != previous.generation) return current;
  if (partner ? !current.retry_partner : current.state != PortState::kRetryRead) return current;
  if (partner) {
    current.retry_partner = false;
    current.partner_bytes = bytes;
    if (!bytes) current.partner_source.reset();
  } else {
    current.state = bytes ? PortState::kReady : PortState::kRefused;
    current.bytes = bytes;
    current.reason = found ? form.reason : why;
    if (bytes) {
      current.stock_state = PortState::kWorking;
      g_jobs.push_back({port, current.generation, (uint8_t)current.character, (uint8_t)current.costume, g_records[port], true});
    } else current.source.reset();
  }
  g_changed.notify_all();
  return current;
}

void run_effects(const Job& job) {
  std::map<std::tuple<uint32_t, uint32_t, wire::Sha256>, std::vector<std::string>> files;
  for (const auto& effect : job.effects)
    files[{effect.file.mod_id, effect.file.file_id, effect.file.sha256}].push_back(wire::hex(effect.part));
  for (auto& [key, wanted] : files) {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      if (g_effects[job.port].generation != job.generation) return;
    }
    const auto& [mod, file, hash] = key;
    auto fetched = fetch_skin(mod, file, wire::hex(hash), true);
    if (!fetched.ok) {
      host::log("opponent effects: mod %u file %u refused: %s", mod, file, fetched.reason.c_str());
      continue;
    }
    const size_t count = wanted.size();
    auto parts = host::cosmetics::peer_draw_parts(job.character, std::move(fetched.bytes), std::move(wanted));
    host::log("opponent effects: mod %u file %u validated %zu/%zu draw parts (%s)",
              mod, file, parts.size(), count, fetched.reason.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    auto& state = g_effects[job.port];
    if (state.generation != job.generation) return;
    auto ready = std::make_shared<EffectParts>(state.ready ? *state.ready : EffectParts{});
    for (auto& part : parts) {
      size_t bytes = 0;
      for (const auto& patch : part.patches)
        bytes += (MU_FX_RECORD + patch.bytes.size() + MU_FX_ALIGN - 1) & ~(size_t(MU_FX_ALIGN) - 1);
      if (!bytes || bytes > MU_FX_LIMIT - state.bytes) continue;
      if (std::any_of(ready->begin(), ready->end(), [&](const auto& old) {
            return old->target == part.target && old->name == part.name;
          })) continue;
      host::log("opponent effects: port %d ready %s / %s", job.port + 1, part.target.c_str(), part.name.c_str());
      ready->push_back(std::make_shared<const EffectDrawPart>(std::move(part)));
      state.bytes += bytes;
    }
    state.ready = std::move(ready);
  }
}

void worker() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(g_mutex);
      g_changed.wait(lock, [] { return !g_jobs.empty(); });
      job = g_jobs.front();
      g_jobs.pop_front();
      const auto generation = job.effects.empty() ? g_generation[job.port] : g_effects[job.port].generation;
      if (generation != job.generation) continue;   // replaced before it started
    }
    if (!job.effects.empty()) {
      try {
        run_effects(job);
      } catch (const std::exception& e) {
        host::log("opponent effects: port %d refused: %s", job.port + 1, e.what());
      }
      std::lock_guard<std::mutex> lock(g_mutex);
      auto& state = g_effects[job.port];
      if (state.generation == job.generation) state.working = false;
      continue;
    }
    if (job.stock) {   // catches its own: a picture never takes the skin away
      run_stock(job);
      continue;
    }
    // Nothing a download holds may end the game: anything thrown is that port's refusal (its retail
    // costume), as any other failed step is.
    try {
      run(job);
    } catch (const std::exception& e) {
      PortSkin out;
      out.state = PortState::kRefused;
      out.character = job.character;
      out.costume = job.costume;
      out.generation = job.generation;
      out.slot = host::cosmetics::costume_slot_file(job.character, job.costume);
      out.reason = std::string("an error while reading it (") + e.what() + ")";
      host::log("opponent skins: port %d: mod %u file %u refused: %s", job.port, job.record.file.mod_id,
                job.record.file.file_id, out.reason.c_str());
      finish(job, out);
    }
  }
}

void wake_worker() {
  if (!g_worker) {
    g_worker = true;
    std::thread(worker).detach();
  }
  g_changed.notify_all();
}

// The disc offset of a costume slot's own file, by which the cosmetics know the skin they serve for
// it; 0 when the open disc has no such file.
uint32_t slot_start(const std::string& slot) {
  uint32_t offset = 0, size = 0;
  return host::disc_find_file(slot, &offset, &size) == host::DiscFileResult::Found && size ? offset : 0;
}

// The skin this machine serves for `slot` itself (a catalog skin the player picked), or "".
std::string own_asset(const std::string& slot) {
  const uint32_t start = slot_start(slot);
  const auto asset = start ? host::cosmetics::applied_asset(start) : std::string();
  return host::cosmetics::is_project_costume(asset) ? std::string() : asset;
}

// A file this machine builds from what it has itself, once per `key`: the retail file of `slot`
// (`source` null), or the served form of the costume `source` gives, by the rule an opponent's machine
// applies to it (peer_skin_policy) unless `policy` says otherwise. Null when it cannot be had.
Bytes built(const std::string& key, const std::string& slot, int port,
            bool (*source)(const std::string& what, const std::string& slot, std::vector<uint8_t>* dat, std::string* why, bool* read_failed),
            const std::string& what, const ServedFormPolicy& policy = peer_skin_policy()) {
  {
    std::lock_guard<std::mutex> lock(g_served_mutex);
    const auto it = g_built.find(key);
    if (it != g_built.end()) return it->second;
  }
  std::vector<uint8_t> retail, dat;
  std::string why;
  Bytes out;
  bool read_failed = false;
  if (!retail_reference(slot, &retail, &why, &read_failed)) {
    host::log("opponent skins: port %d: %s for %s: no retail reference (%s)", port, source ? what.c_str() : "retail file",
              slot.c_str(), why.c_str());
    if (read_failed) return nullptr;
  } else if (!source) {
    out = std::make_shared<const std::vector<uint8_t>>(std::move(retail));
  } else if (!source(what, slot, &dat, &why, &read_failed)) {
    host::log("opponent skins: port %d: %s for %s refused: %s", port, what.c_str(), slot.c_str(), why.c_str());
    if (read_failed) return nullptr;
  } else {
    ServedForm served = costume_served_form(retail, dat, slot, policy);
    if (served.ok) {
      host::log("opponent skins: port %d: %s ready for %s (%zu bytes): %s", port, what.c_str(), slot.c_str(),
                served.bytes.size(), served.reason.c_str());
      out = std::make_shared<const std::vector<uint8_t>>(std::move(served.bytes));
    } else {
      host::log("opponent skins: port %d: %s for %s refused: served form: %s", port, what.c_str(), slot.c_str(),
                served.reason.c_str());
    }
  }
  std::lock_guard<std::mutex> lock(g_served_mutex);
  return g_built.emplace(key, out).first->second;
}

// An opponent's ready skin in another costume of its fighter than the one picked (Teams plays each
// player in their team's color, after the pick that named the skin): the served form of the same
// costume file for `slot`, built against `slot`'s own retail file, so its skeleton and rest pose are
// that slot's (peer_skin_policy, as for the slot picked). The sender's machine wears its own skin the
// same way (costume_slots.cpp served_for). Built once per pick and slot; null when `slot` is no
// costume of that fighter (or the partner's), or the skin does not pass for it.
Bytes recolored(int port, const PortSkin& remote, const std::string& slot) {
  bool partner = false;
  if (remote.state != PortState::kReady ||
      costume_of_slot((uint8_t)remote.character, slot, remote.partner_source != nullptr, &partner) < 0)
    return nullptr;
  const std::string low = lower(slot);
  {
    std::lock_guard<std::mutex> lock(g_served_mutex);
    if (g_recolor_generation[port] != remote.generation) {
      g_recolored[port].clear();
      g_recolor_generation[port] = remote.generation;
    }
    const auto it = g_recolored[port].find(low);
    if (it != g_recolored[port].end()) return it->second;
  }
  std::vector<uint8_t> retail;
  std::string why;
  Bytes out;
  const char* made_for = partner ? remote.partner_slot.c_str() : remote.slot.c_str();
  bool read_failed = false;
  if (!retail_reference(slot, &retail, &why, &read_failed)) {
    host::log("opponent skins: port %d: the skin for %s in %s (the color played): no retail reference (%s); its retail costume",
              port, made_for, slot.c_str(), why.c_str());
    if (read_failed) return nullptr;
  } else {
    try {
      out = recolor_form(remote, slot, retail, &why);
    } catch (const std::exception& e) {   // the game's thread: a refusal, never the end of the game
      out = nullptr;
      why = std::string("an error while building it (") + e.what() + ")";
    }
    if (out)
      host::log("opponent skins: port %d: the skin for %s ready in %s, the color played (%zu bytes): %s", port, made_for,
                slot.c_str(), out->size(), why.c_str());
    else
      host::log("opponent skins: port %d: the skin for %s refused in %s, the color played: %s; its retail costume", port,
                made_for, slot.c_str(), why.c_str());
  }
  std::lock_guard<std::mutex> lock(g_served_mutex);
  if (g_recolor_generation[port] != remote.generation) return out;   // a newer pick meanwhile: not kept
  return g_recolored[port].emplace(low, out).first->second;
}

// A skin file on this machine (the test hook): the costume for `slot` out of it.
bool file_source(const std::string& path, const std::string& slot, std::vector<uint8_t>* dat, std::string* why, bool*) {
  std::vector<uint8_t> download;
  if (!read_file(fs::u8path(path), kMaxSkinBytes * 4, &download)) { *why = "cannot read " + path; return false; }
  const fs::path scratch = fs::u8path(cache_folder()) / L"port-test.unpacked";
  return costume_from_download(download, slot, scratch.u8string(), dat, why);
}
// A catalog skin of this machine: its file as the game would load it.
bool asset_source(const std::string& asset_id, const std::string&, std::vector<uint8_t>* dat, std::string* why,
                  bool* read_failed) {
  std::string thumbnail;
  if (!host::cosmetics::costume_file(asset_id, dat, &thumbnail, read_failed) || dat->empty()) { *why = "the skin's file cannot be read"; return false; }
  return true;
}

// MELEE_TEST_PORT_SKIN's file for `port`, or "".
std::string test_port_file(int port) {
  const char* hook = host::test_env::automated_getenv("MELEE_TEST_PORT_SKIN");
  if (!hook || !*hook) return {};
  const std::string spec = hook;
  size_t from = 0;
  while (from <= spec.size()) {
    size_t end = spec.find(';', from);
    if (end == std::string::npos) end = spec.size();
    const std::string item = spec.substr(from, end - from);
    if (item.size() > 2 && item[1] == ':' && item[0] - '0' == port) return item.substr(2);
    from = end + 1;
  }
  return {};
}

}  // namespace

const char* scope_name(Scope scope) {
  return scope == Scope::kOff ? "off" : scope == Scope::kDirectTeams ? "on in Direct and Teams only" : "on everywhere";
}
Scope scope_of_setting(const std::string& value) {
  return value == "0" ? Scope::kOff : value == "2" ? Scope::kDirectTeams : Scope::kEverywhere;
}
void set_scope(Scope scope) {
  if (scope != Scope::kOff && scope != Scope::kDirectTeams) scope = Scope::kEverywhere;
  const bool applied = enabled();
  if (g_scope.exchange((int)scope) != (int)scope) host::log("opponent skins: %s", scope_name(scope));
  if (applied && !enabled()) reset();   // no longer applies here: every port forgotten
}
Scope scope() { return (Scope)g_scope.load(); }
void set_mode_probe(int (*mode)()) { g_mode_probe = mode; }
bool scope_applies(Scope scope, int mode) {
  if (scope == Scope::kOff) return false;
  if (scope == Scope::kEverywhere) return true;
  return mode < 0 || mode == 2 || mode == 3;   // Direct, Teams (slippi_net.h Matchmaking::OnlinePlayMode)
}
bool enabled() {
  const auto probe = g_mode_probe.load();
  return scope_applies(scope(), probe ? probe() : -1);
}
bool effects_enabled() {
  return enabled() && host::release_scope::on(host::release_scope::kParticles);
}

void prepare_effects() { host::cosmetics::prepare_effect_patches(); }

slippi::effect_patch::Inbox::Result receive_effect_patch(slippi::effect_patch::Inbox& inbox,
                                                        const uint8_t* data, size_t size, uint64_t now_ms) {
  if (!effects_enabled()) return slippi::effect_patch::Inbox::Result::Ignored;
  return inbox.receive(data, size, now_ms, host::cosmetics::effect_patch_slot);
}

std::shared_ptr<const EffectParts> peer_effects(int port) {
  if (port < 0 || port >= kPorts || !effects_enabled()) return {};
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto& state = g_effects[port];
  if (!state.direct) return state.ready;
  if (!state.ready) return state.direct;
  auto combined = std::make_shared<EffectParts>(*state.direct);
  for (const auto& part : *state.ready)
    if (std::none_of(state.direct->begin(), state.direct->end(), [&](const auto& typed) {
          return part->target == typed->target && part->name == typed->name;
        })) combined->push_back(part);
  return combined;
}

bool match_files_working() {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (int i = 0; i < kPorts; ++i)
    if (g_effects[i].working || g_ports[i].state == PortState::kWorking) return true;
  return false;
}

bool opponent_effects_selected(int port, uint8_t fighter, const wire::Message& message,
                               const slippi::effect_patch::Batch& typed) {
  if (port < 0 || port >= kPorts || !effects_enabled()) return true;
  EffectParts direct;
  const bool accepted = !typed.count || host::cosmetics::effect_patch_draw(fighter, typed, &direct);
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!effects_enabled()) return true;
  for (const auto& part : direct)
    host::log("opponent effects: port %d direct %s / %s", port + 1, part->target.c_str(), part->name.c_str());
  auto& state = g_effects[port];
  const auto& refs = message.effects;
  if (message.effect_fighter != fighter || refs.empty()) {
    state = PeerEffects{-1, state.generation + 1};
    if (!direct.empty()) state.direct = std::make_shared<const EffectParts>(std::move(direct));
    return accepted;
  }
  if (state.fighter != fighter || state.refs != refs)
    state = PeerEffects{fighter, state.generation + 1, refs};
  state.direct = direct.empty() ? nullptr : std::make_shared<const EffectParts>(std::move(direct));
  if (state.working || (state.ready && state.ready->size() == refs.size())) return accepted;
  state.working = true;
  Job job{port, state.generation, fighter};
  job.effects = refs;
  g_jobs.push_back(std::move(job));
  wake_worker();
  return accepted;
}
void set_enabled(bool on) { set_scope(on ? Scope::kEverywhere : Scope::kOff); }

PortSkin port_skin(int port) {
  if (port < 0 || port >= kPorts) return {};
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_ports[port];
}

PortState wait_port(int port, int timeout_ms) {
  if (port < 0 || port >= kPorts) return PortState::kNone;
  std::unique_lock<std::mutex> lock(g_mutex);
  g_changed.wait_for(lock, std::chrono::milliseconds(timeout_ms < 0 ? 0 : timeout_ms),
                     [port] { return g_ports[port].state != PortState::kWorking; });
  return g_ports[port].state;
}

PortState worn_stock(int port, Bytes* pixels) {
  pixels->reset();
  if (port < 0 || port >= kPorts) return PortState::kNone;
  uint64_t worn = 0;
  {
    std::lock_guard<std::mutex> lock(g_served_mutex);
    worn = g_worn_generation[port];
  }
  if (!worn) return PortState::kNone;
  std::lock_guard<std::mutex> lock(g_mutex);
  const PortSkin& p = g_ports[port];
  if (p.state != PortState::kReady || p.generation != worn) return PortState::kNone;
  if (p.stock_state == PortState::kReady && p.stock) {
    *pixels = p.stock;
    return PortState::kReady;
  }
  return p.stock_state == PortState::kWorking ? PortState::kWorking : PortState::kNone;
}

void opponent_selected(int port, uint8_t character, uint8_t costume, const std::vector<wire::Record>& records) {
  if (port < 0 || port >= kPorts || !enabled()) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  PortSkin& current = g_ports[port];
  // An unchanged lock-in can reach the VS splash on the very next frame. Keep the verified bytes
  // available there and in the match. A new peer, changed record or failed file still goes through
  // the normal validation path. The generation describes this skin and its pending stock job.
  if (records.size() == 1 && (current.state == PortState::kReady || current.state == PortState::kRetryRead) &&
      current.character == character &&
      current.costume == costume && same_skin(g_records[port], records.front()) &&
      (!records.front().has_partner || current.partner_bytes || current.retry_partner)) {
    if (current.stock_state == PortState::kRefused) {
      current.stock_state = PortState::kWorking;
      g_jobs.push_back({port, current.generation, character, costume, records.front(), true});
      g_changed.notify_all();
    }
    return;
  }
  const uint64_t generation = ++g_generation[port];
  const bool had = current.state != PortState::kNone;
  current = PortSkin{};
  if (records.empty()) {
    g_records[port] = wire::Record{};
    if (had) host::log("opponent skins: port %d: no skin for this pick (retail costume)", port);
    g_changed.notify_all();
    return;
  }
  // slippi_net binds every record to the sender's port, so there is one.
  Job job{port, generation, character, costume, records.front()};
  g_records[port] = job.record;
  current.state = PortState::kWorking;
  current.character = character;
  current.costume = costume;
  g_jobs.push_back(job);
  host::log("opponent skins: port %d: wants mod %u file %u (sha256 %.12s...)%s for character %u costume %u", port,
            job.record.file.mod_id, job.record.file.file_id, wire::hex(job.record.file.sha256).c_str(),
            job.record.has_partner ? " with a partner file" : "", character, costume);
  wake_worker();
}

void reset() {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (int p = 0; p < kPorts; ++p) {
    ++g_generation[p];
    g_ports[p] = PortSkin{};
    g_records[p] = wire::Record{};
    g_effects[p] = PeerEffects{-1, g_effects[p].generation + 1};
  }
  g_jobs.clear();
  g_changed.notify_all();
  g_local_port = -1;
  std::lock_guard<std::mutex> served(g_served_mutex);
  for (auto& answer : g_answer) answer = Answer{};
  g_built.clear();
  for (auto& r : g_recolored) r.clear();
  for (auto& w : g_worn_generation) w = 0;
}

bool local_payload(uint8_t port, uint8_t character, uint8_t costume, std::vector<uint8_t>* payload,
                   wire::Variants* variants) {
  payload->clear();
  // The local port is kept with the setting off too: the player's own costume slot is shown to them
  // whatever the setting says (served_costume).
  if (port < kPorts) g_local_port = port;
  wire::Message announcement;
  announcement.sender_port = port;
  announcement.effect_fighter = character;
  auto effects = local_effects(port, character);
  announcement.effects = std::move(effects.legacy);
  const auto announce = [&] {
    if (!announcement.records.empty() || !announcement.effects.empty()) *payload = wire::encode(announcement);
    if (!variants || !effects.direct.count) return !payload->empty();
    announcement.effects = std::move(effects.website);
    if (!announcement.records.empty() || !announcement.effects.empty()) variants->website = wire::encode(announcement);
    variants->direct = effects.direct;
    return true;
  };
  if (!enabled()) return announce();
  const char* hook = host::test_env::automated_getenv("MELEE_TEST_SEND_SKIN");
  if (!hook || !*hook) {
    // The player's own skin for this pick, when the mod browser recorded its SSBM Nucleus ids and its
    // served form passes here (what the opponent's machine will build from the same file): the skin
    // picked as a costume slot on the select screen, else (a mod disc's skin picked with L / R) the
    // one this machine serves for the pick's costume file. The message names the skin by its ids;
    // the pick itself (0x82) carries the retail costume either way.
    const std::string slot = host::cosmetics::costume_slot_file(character, costume);
    std::string slot_partner;
    const std::string picked = slot.empty() ? std::string() : host::costume_slots::online_announce(character, costume, &slot_partner);
    const std::string asset = !picked.empty() ? picked : slot.empty() ? std::string() : own_asset(slot);
    wire::Record r;
    if (asset.empty() || !origin_of(asset, &r.file)) return announce();
    if (picked.empty() && !built("asset:" + asset + "|" + slot, slot, port, asset_source, asset)) {
      host::log("opponent skins: own skin %s for %s does not pass; nothing sent", asset.c_str(), slot.c_str());
      return announce();
    }
    const auto voice_hash = [](const std::string& id, wire::Sha256* hash) {
      auto voice = host::cosmetics::costume_voice(id, false);
      if (!voice.bytes) voice = host::cosmetics::costume_voice(id, true);
      if (voice.bytes) wire::from_hex(voice.sha256, hash);
    };
    voice_hash(asset, &r.voice);
    r.port = port;
    r.character = character;
    r.costume = costume;
    if (wire::two_file_character(character)) {
      const std::string other = partner_slot(character, costume);
      const std::string partner = other.empty() ? std::string() : !picked.empty() ? slot_partner : own_asset(other);
      r.has_partner = !partner.empty() && origin_of(partner, &r.partner) &&
                      (!picked.empty() || built("asset:" + partner + "|" + other, other, port, asset_source, partner) != nullptr);
      if (r.has_partner) voice_hash(partner, &r.partner_voice);
      else r.partner = wire::FileRef{};
    }
    announcement.records.push_back(r);
    host::log("opponent skins: own skin %s for %s: mod %u file %u%s", asset.c_str(), slot.c_str(), r.file.mod_id,
              r.file.file_id, r.has_partner ? " with its partner file" : "");
    return announce();
  }
  const std::string spec = hook;
  if (spec == "malformed") {   // a record count with no record after it
    *payload = {'M', 'U', 'S', wire::kVersion, port, 1};
    return true;
  }
  wire::Message m;
  m.sender_port = port;
  wire::Record r;
  r.port = spec == "otherport" ? (uint8_t)((port + 1) % 4) : port;
  r.character = character;
  r.costume = costume;
  if (spec == "otherport") {
    r.file.mod_id = 1; r.file.file_id = 1; r.file.sha256.fill(0x11);
  } else {
    std::vector<std::string> parts;
    size_t from = 0;
    for (size_t at; (at = spec.find(':', from)) != std::string::npos; from = at + 1) parts.push_back(spec.substr(from, at - from));
    parts.push_back(spec.substr(from));
    const auto file_ref = [&](size_t i, wire::FileRef* f) {
      f->mod_id = (uint32_t)std::strtoul(parts[i].c_str(), nullptr, 10);
      f->file_id = (uint32_t)std::strtoul(parts[i + 1].c_str(), nullptr, 10);
      return wire::from_hex(parts[i + 2], &f->sha256);
    };
    if ((parts.size() != 3 && parts.size() != 6) || !file_ref(0, &r.file) || (parts.size() == 6 && !file_ref(3, &r.partner))) {
      host::log("opponent skins: MELEE_TEST_SEND_SKIN not understood, nothing sent");
      return false;
    }
    r.has_partner = parts.size() == 6;
  }
  m.records.push_back(r);
  *payload = wire::encode(m);
  if (payload->empty()) {
    host::log("opponent skins: the test skin does not fit this pick (character %u costume %u), nothing sent", character, costume);
    return false;
  }
  return true;
}

std::string partner_slot(uint8_t character, uint8_t costume) {
  if (character == 14) {   // Nana: her colours in the costume order (cosmetic_mods_internal.h families[])
    static const char* const nana[] = {"Nr", "Ye", "Aq", "Wh"};
    return costume < 4 ? std::string("PlNn") + nana[costume] + ".dat" : std::string();
  }
  if (character == 18) return host::cosmetics::costume_slot_file(19, costume);
  if (character == 19) return host::cosmetics::costume_slot_file(18, costume);
  return {};
}

int costume_of_slot(uint8_t character, const std::string& slot, bool with_partner, bool* partner) {
  *partner = false;
  const std::string low = lower(slot);
  if (low.empty()) return -1;
  for (int k = 0; k < 8; ++k) {
    const std::string own = host::cosmetics::costume_slot_file(character, k);
    if (!own.empty() && lower(own) == low) return k;
  }
  if (!with_partner) return -1;
  for (int k = 0; k < 8; ++k) {
    const std::string other = partner_slot(character, (uint8_t)k);
    if (!other.empty() && lower(other) == low) {
      *partner = true;
      return k;
    }
  }
  return -1;
}

std::shared_ptr<const std::vector<uint8_t>> recolor_form(const PortSkin& remote, const std::string& slot,
                                                         const std::vector<uint8_t>& retail_slot_bytes, std::string* why) {
  bool partner = false;
  if (remote.state != PortState::kReady) {
    *why = "no skin ready for this port";
    return nullptr;
  }
  if (costume_of_slot((uint8_t)remote.character, slot, remote.partner_source != nullptr, &partner) < 0) {
    *why = slot + " is no costume of this pick's fighter";
    return nullptr;
  }
  const auto& source = partner ? remote.partner_source : remote.source;
  if (!source) {
    *why = "no costume file kept for it";
    return nullptr;
  }
  ServedForm served = costume_served_form(retail_slot_bytes, *source, slot, peer_skin_policy());   // as for the slot picked
  if (!served.ok) {
    *why = "served form: " + served.reason;
    return nullptr;
  }
  *why = served.reason;
  return std::make_shared<const std::vector<uint8_t>>(std::move(served.bytes));
}

bool retail_reference(const std::string& slot, std::vector<uint8_t>* bytes, std::string* why, bool* read_failed) {
  const RetailCostume* known = nullptr;
  for (const auto& c : kRetailCostumes)
    if (lower(c.file) == lower(slot)) known = &c;
  if (!known) { *why = slot + " is not a retail costume"; return false; }
  uint32_t offset = 0, size = 0;
  const auto found = host::disc_find_file(known->file, &offset, &size);
  if (found == DiscFileResult::ReadFailed) {
    if (read_failed) *read_failed = true;
    *why = "the open disc's file table could not be read";
    return false;
  }
  if (found == DiscFileResult::Missing) { *why = "the open disc has no " + slot; return false; }
  if (size != known->size) { *why = "the open disc's " + slot + " is not the retail 1.02 file (size)"; return false; }
  bytes->resize(size);
  if (!host::disc_read(offset, bytes->data(), size)) {
    if (read_failed) *read_failed = true;
    *why = "the open disc's " + slot + " could not be read";
    return false;
  }
  if (host::sha256_hex(bytes->data(), bytes->size()) != known->sha256) {
    *why = "the open disc's " + slot + " is not the retail 1.02 file (hash)";
    return false;
  }
  return true;
}

bool pick_costume_file(const std::vector<uint8_t>& file, const std::string& slot, std::string* why) {
  if (file.size() >= 4 && std::memcmp(file.data(), "PK\x03\x04", 4) == 0) {
    *why = "the listed file is an archive, not a costume file";
    return false;
  }
  const auto identity = host::cosmetics::testing::inspect_costume(file);   // an extra color: its Default slot
  if (!identity.ok) {
    *why = "the listed file is not a costume file (" + identity.error + ")";
    return false;
  }
  // Of the pick's fighter. Which color it was made for is not held against it: the served form is
  // built for the slot played from any color's file of that fighter, as it always was.
  if (lower(identity.target_path).compare(0, 4, lower(slot), 0, 4) != 0) {
    *why = "the listed file is a costume for " + identity.target_path + ", not for the fighter of " + slot + ", the pick";
    return false;
  }
  return true;
}

bool costume_from_download(const std::vector<uint8_t>& download, const std::string& slot, const std::string& scratch_dir,
                           std::vector<uint8_t>* dat, std::string* why) {
  const bool zip = download.size() >= 4 && std::memcmp(download.data(), "PK\x03\x04", 4) == 0;
  if (!zip) {
    *dat = download;   // one DAT; costume_served_form judges it
    return true;
  }
  (void)scratch_dir;   // read in memory now (archive_unpack.h); nothing is unpacked to disk
  // A skin post is a handful of files: the costume, maybe its partner, pictures, a read-me.
  host::archive::Zip archive;
  std::string bad;
  if (!archive.open_memory(download, {64, 64ull << 20, 64ull << 20, 250}, &bad)) {
    *why = "the download is not a zip this build unpacks (" + bad + ")";
    return false;
  }
  const std::string fighter = lower(slot.substr(0, 4));   // "plfx"
  // (slot it is for, bytes): the retail costumes, then the extra colors ("plfcyx.dat", as published)
  std::vector<std::pair<std::string, std::vector<uint8_t>>> costumes, extras;
  int files = 0;
  for (const host::archive::Entry& e : archive.entries()) {
    if (e.folder()) continue;
    const std::string ext = e.extension();   // from the name's bytes: a legacy-encoded name must not throw
    if (ext != ".dat" && ext != ".usd") continue;
    ++files;
    std::vector<uint8_t> bytes;
    if (e.size > kMaxCostumeBytes || !archive.read(e, &bytes, &bad)) continue;
    const auto identity = host::cosmetics::testing::inspect_costume(bytes);   // an extra color: its Default slot
    if (!identity.ok || lower(identity.target_path).rfind(fighter, 0) != 0) continue;
    (identity.extra_colour.empty() ? costumes : extras)
        .emplace_back(lower(host::cosmetics::costume_published_slot(identity)), std::move(bytes));
  }
  // The retail costumes first, as before extra colors: the one made for the slot, else the only one.
  // An extra color only when the download has no retail costume of the fighter, and just one extra.
  int exact = -1, matches = 0;
  for (size_t i = 0; i < costumes.size(); ++i)
    if (costumes[i].first == lower(slot)) { exact = (int)i; ++matches; }
  if (matches == 1) { *dat = std::move(costumes[(size_t)exact].second); return true; }
  if (matches == 0 && costumes.size() == 1) { *dat = std::move(costumes.front().second); return true; }
  if (costumes.empty() && extras.size() == 1) { *dat = std::move(extras.front().second); return true; }
  const size_t all = costumes.size() + extras.size();
  *why = !all ? "no costume of this fighter in the download (" + std::to_string(files) + " game files)"
              : std::to_string(all) + " costumes of this fighter in the download, " +
                    (matches ? std::to_string(matches) + " for " + slot : "none for " + slot);
  return false;
}

std::string costume_file_name(const std::string& name) {
  return !name.empty() && name.back() == '.' ? name + "dat" : name;
}

bool served_costume(int port, const std::string& given, bool online, Bytes* bytes, int costume) {
  bytes->reset();
  // The one place a costume file's name enters the host from the game: made the host's own form here,
  // so the costume slots, an opponent's skin, the Teams color and the worn stock icon all see one name.
  const std::string slot = costume_file_name(given);
  if (port < 0 || port >= kPorts || slot.empty()) return false;
  const std::string low = lower(slot);
  Bytes out;
  const char* why = "";
  std::string slot_asset;
  // What the port's fighter wears from an opponent's skin (worn_stock): that pick's generation, 0 none;
  // a partner file (Nana's, Sheik's) leaves it as it is.
  uint64_t wears = 0;
  bool partner_file = false;
  host::cosmetics::VoicePack voice[2];
  // The port's own costume slot (an installed skin picked on the select screen), with the setting on
  // or off: offline every human port's pick, online the local player's.
  const int local = host::netplay::has_command_handler() ? host::netplay::local_player_slot() : g_local_port.load();
  out = host::costume_slots::served_for(port, slot, online, local, &slot_asset, costume);
  if (out) why = "its costume slot";
  if (out || !enabled()) {
    // (the setting off: nothing else is served)
  } else if (const std::string file = test_port_file(port); !file.empty()) {
    out = built("test:" + file + "|" + low, slot, port, file_source, file);
    why = "the test skin";
  } else if (online) {
    const PortSkin remote = retry_read(port, slot);
    if (remote.state == PortState::kReady) {
      bool partner = false;
      partner_file = costume_of_slot((uint8_t)remote.character, slot, true, &partner) >= 0 && partner;
    }
    if (remote.state == PortState::kReady && lower(remote.slot) == low) {
      out = remote.bytes;
      why = "the opponent's skin";
    } else if (remote.state == PortState::kReady && !remote.partner_slot.empty() && lower(remote.partner_slot) == low &&
               remote.partner_bytes) {
      out = remote.partner_bytes;
      why = "the opponent's skin (partner file)";
    } else if (remote.state == PortState::kReady) {
      out = recolored(port, remote, slot);   // a Teams color: the same skin, that slot's served form
      if (out) why = "the opponent's skin in the color played";
    }
    if (out) {
      const auto& primary = partner_file ? remote.partner_voice : remote.voice;
      const auto& companion = partner_file ? remote.voice : remote.partner_voice;
      for (int language = 0; language < 2; language++) {
        if (primary[language].bytes) voice[language] = primary[language];
        else if (remote.partner_bytes) voice[language] = companion[language];
      }
    }
    if (out && !partner_file) wears = remote.generation;
    const std::string asset = out ? std::string() : own_asset(slot);
    if (!out && !asset.empty() && port == g_local_port.load()) {
      // The player's own screen: the peer rule (own_skin_policy), so a skin an opponent's machine would
      // refuse is the retail costume here too.
      out = built("own:" + asset + "|" + low, slot, port, asset_source, asset, own_skin_policy());
      why = "the player's own skin";
      if (out) slot_asset = asset;
    }
    if (!out && !asset.empty()) {
      // This machine serves its own skin for the slot; another port (or the player's own, when the
      // skin does not pass) shows the retail costume, as the opponent's machine shows it.
      out = built("retail|" + low, slot, port, nullptr, "");
      why = "the retail costume (this machine's own skin stays on its own port)";
    }
  }
  // A legacy disc-slot skin can already be worn without a per-port replacement.
  if (!out && (!online || local == port)) {
    const auto start = slot_start(slot);
    if (start && (!online || host::cosmetics::online_allowed(start))) {
      slot_asset = host::cosmetics::applied_asset(start);
    }
  }
  std::lock_guard<std::mutex> lock(g_served_mutex);
  if (!partner_file) g_worn_generation[port] = wears;
  Answer& answer = g_answer[port];
  if (out && (lower(answer.slot) != low || answer.bytes != out))
    host::log("opponent skins: port %d loads %s%s%s for %s (%zu bytes)", port, why, slot_asset.empty() ? "" : " ",
              slot_asset.c_str(), slot.c_str(), out->size());
  answer.slot = slot;
  answer.bytes = out;
  answer.voice_asset = std::move(slot_asset);
  std::move(voice, voice + 2, answer.voice);
  *bytes = out;
  return out != nullptr;
}

host::cosmetics::VoicePack served_voice(int port, const std::string& given, bool japanese) {
  if (port < 0 || port >= kPorts) return {};
  const std::string slot = costume_file_name(given);
  std::string asset;
  {
    std::lock_guard<std::mutex> lock(g_served_mutex);
    const Answer& answer = g_answer[port];
    if (slot.empty() || lower(answer.slot) != lower(slot)) return {};
    if (answer.voice[japanese].bytes) return enabled() ? answer.voice[japanese] : host::cosmetics::VoicePack{};
    asset = answer.voice_asset;
  }
  if (asset.empty()) return {};
  auto voice = host::cosmetics::costume_voice(asset, japanese);
  if (voice.bytes) return voice;
  const auto partner = host::cosmetics::costume_partner(slot);
  return partner.empty() ? host::cosmetics::VoicePack{} :
         host::cosmetics::costume_voice(host::cosmetics::partner_skin(asset, partner), japanese);
}

}  // namespace host::skins
