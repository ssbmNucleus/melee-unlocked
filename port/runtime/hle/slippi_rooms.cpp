// Hosted Rotation v1. The worker serializes every HTTP operation for a seat.
// The game thread only copies the latest menu frame and queues button presses.
#include "slippi_rotation.h"
#include "../abi/mu_wire.gen.h"
#include "http_client.h"
#include "test_env.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <random>
#include <regex>

namespace slippi::rotation {
namespace rooms {
using json = nlohmann::json;
using namespace std::chrono;
using Clock = steady_clock;
using Frame = std::array<uint8_t, MUW_ROTATION_RX_SIZE>;

bool endpoint(const std::string& url, bool local) {
  static const std::regex loop(R"(http://127\.0\.0\.1:([1-9][0-9]{0,4})/api/rooms)");
  static const std::regex secure(R"(https://[a-zA-Z0-9.-]+(:[0-9]{1,5})?/api/rooms)");
  std::smatch m;
  if (std::regex_match(url, m, loop)) return local && host::test_env::agent_copy() && std::stoi(m[1]) <= 65535;
  return !local && !host::test_env::agent_copy() && std::regex_match(url, secure);
}

bool fixture() {
  return Matchmaking::local_peer.enabled && host::test_env::agent_copy();
}

std::string request_id() {
  std::random_device random;
  std::string id = "xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx";
  for (char& c : id) {
    if (c == 'x') c = "0123456789abcdef"[random() % 16];
    if (c == 'y') c = "89ab"[random() % 4];
  }
  return id;
}

void require(bool ok) {
  if (!ok) throw std::runtime_error("Invalid room reply");
}

std::string uuid(const std::string& value) {
  static const std::regex pattern("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
  require(std::regex_match(value, pattern));
  return value;
}

std::string token(const std::string& value) {
  static const std::regex pattern("[a-zA-Z0-9_-]{43}");
  require(std::regex_match(value, pattern));
  return value;
}

std::string invite(std::string value) {
  for (char& c : value) {
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
  }
  static const std::regex pattern("[0-9A-HJKMNP-TV-Z]{5}-[0-9A-HJKMNP-TV-Z]{5}");
  require(std::regex_match(value, pattern));
  return value;
}

std::string target(const std::string& code) {
  const auto sj = utf8_to_shiftjis(code);
  require(!sj.empty() && sj.size() <= 18 && shiftjis_to_utf8(sj) == code);
  // CP932 ranges for hiragana, katakana and the prolonged sound mark.
  static const std::regex pattern(R"((?:[A-Z0-9]|\x82[\x9f-\xf1]|\x83[\x40-\x7e\x80-\x96]|\x81\x5b){1,7}#[0-9]{1,7})");
  require(std::regex_match(sj, pattern));
  return sj;
}

bool nickname(const std::string& name) {
  static const std::regex pattern("[A-Za-z0-9 ._!?-]{1,10}");
  return std::regex_match(name, pattern) && name.front() != ' ' && name.back() != ' ' &&
         name.find("  ") == std::string::npos;
}

void tell(uint8_t* reply, const std::string& text) {
  std::snprintf(reinterpret_cast<char*>(muw_rotation_rx_notice_mut(reply)), MUW_ROTATION_RX_NOTICE_BYTES, "%s", text.c_str());
}

// What to show the player for a refused request.
std::string reason(const host::http::Response& r, bool entering) {
  auto body = json::parse(r.body, nullptr, false);
  auto code = body.is_object() ? body.value("/error/code"_json_pointer, "") : "";
  if (r.status == 429) return "Try again in " + std::to_string(std::max(r.retry_after, 1)) + " s";
  if (code == "closed") return "Rooms are offline";
  if (!entering) return "Room closed or timed out";
  if (code == "room_full") return "Room is full";
  if (code == "wrong_version") return "Host has another version";
  return code == "join_refused" ? "Wrong or expired code" : "Room service error";
}

struct Action {
  std::string op;
  json extra = json::object();
};

// Entry limits apply across canceled sessions. Only the pending entry may reuse its request ID.
Clock::time_point enter_after{};
int entry_failures = 0;
bool accelerated() {
  return fixture() && host::test_env::automated_getenv("MELEE_TEST_ROTATION_FAST");
}
milliseconds backoff(int& failures) {
  return milliseconds(std::min(59000, 5000 << std::min(failures++, 4)) + std::random_device{}() % 1000) /
         (accelerated() ? 25 : 1);
}

struct Seat {
  std::string url, id, me, bearer, code, lineup, said;
  json entry, pair, started;
  Frame frame{};
  int revision = 0, round = 0, seq = 0, failures = 0;
  bool leaving = false, refresh = false, recover = false, ready = false, taken = false;
  bool retiring = false, queued = false, sending_ready = false, sitting = false;
  int reverse = 0;
  std::deque<Action> actions;
  Matchmaking::MatchSearchSettings search;
  Clock::time_point due{}, wait{}, polled{};
  milliseconds interval{10000};
  int64_t deadline = 0, invite_until = 0, closes_at = 0;
  Clock::time_point expires = Clock::time_point::max(), renew = expires, closes = expires;

  bool mine() const { return pair.size() == 2 && muw_rotation_rx_me(frame.data()) < 2; }
  int phase() const { return muw_rotation_rx_phase(frame.data()); }
  bool usable() const { return Clock::now() < expires && !recover && !leaving && !muw_rotation_rx_error(frame.data()); }
  bool synced() const { return usable() && !refresh; }

  void cancel() {
    ready = taken = queued = false;
    search = {};
    retiring = true;
    actions.clear();
    actions.push_back({"cancel"});
  }

  void snapshot(const json& s, bool full) {
    int next = s.at("revision"), number = s.at("round");
    if (next < revision) { refresh = true; return; }
    require(next > 0 && number > 0 && number >= round);
    const auto& members = s.at("members");
    const auto& line = s.at("line");
    const auto& fighters = s.at("pair");
    const auto& flags = s.at("ready");
    auto ids = line.get<std::vector<std::string>>();
    for (const auto& x : s.at("stands")) ids.push_back(x);
    require(members.is_array() && !members.empty() && members.size() <= 8 && members.size() == ids.size());
    require(fighters.is_array() && fighters.size() == std::min<size_t>(2, line.size()));
    auto index = [&](const std::string& key) { return int(std::find(ids.begin(), ids.end(), key) - ids.begin()); };
    const int local = index(me), owner = index(s.at("host"));
    require(local < int(ids.size()) && owner < int(ids.size()));
    Frame temp{};
    auto b = temp.data();
    muw_rotation_rx_set_me(b, local);
    muw_rotation_rx_set_owner(b, owner);
    muw_rotation_rx_set_count(b, unsigned(members.size()));
    muw_rotation_rx_set_end(b, unsigned(line.size()));
    muw_rotation_rx_set_revision(b, next);
    muw_rotation_rx_set_round(b, number);
    muw_rotation_rx_set_loser(b, s.at("stays") == "loser");
    muw_rotation_rx_set_length(b, s.at("best_of").get<int>());
    for (int i = 0; i < 2; ++i) muw_rotation_rx_set_games(b, i, s.at("score").at(i).get<int>());
    unsigned mask = 0;
    std::string key;
    for (int i = 0; i < int(ids.size()); ++i) {
      const auto& m = members.at(i);
      const std::string name = m.at("name");
      require(m.at("id") == uuid(ids[i]) && index(ids[i]) == i && nickname(name));
      std::memcpy(muw_rotation_rx_members_name_mut(b, i), name.data(), name.size());
      muw_rotation_rx_set_members_wins(b, i, m.at("wins").get<int>());
      muw_rotation_rx_set_members_streak(b, i, m.at("streak").get<int>());
      muw_rotation_rx_set_members_fighter(b, i, m.at("pick").is_null() ? 255 : m.at("pick").get<int>());
      if (i < int(fighters.size())) {
        require(fighters.at(i) == ids[i]);
        key += "/" + ids[i];
        if (std::find(flags.begin(), flags.end(), ids[i]) != flags.end()) mask |= 1 << i;
      }
    }
    muw_rotation_rx_set_ready(b, mask);
    const std::string phase_name = s.at("phase");
    int phase = phase_name == "idle" ? MU_ROT_IDLE : phase_name == "setup" ? MU_ROT_SELECT :
                phase_name == "playing" ? MU_ROT_PLAY : phase_name == "settling" ? MU_ROT_FINISH : -1;
    require(phase >= 0 && (!phase || fighters.size() == 2));
    muw_rotation_rx_set_phase(b, phase);
    // Someone else replaced the code this client created or typed.
    const int64_t until = s.at("invite_expires_at");
    if (invite_until && until != invite_until) code.clear();
    invite_until = until;
    closes_at = s.at("closes_at");
    if (!code.empty()) std::memcpy(muw_rotation_rx_invite_mut(b), code.data(), 11);
    const auto& recent = s.at("recent");
    if (!recent.empty()) {
      const auto& result = recent.at(0);
      auto name = [&](const std::string& mid) -> std::string {
        int i = index(mid);
        return i < int(ids.size()) ? members.at(i).at("name").get<std::string>() : "Player";
      };
      std::string notice;
      if (result.at("outcome") == "tie") notice = "Tie: replay";
      else if (result.contains("canceled_by")) notice = name(result.at("canceled_by")) + " canceled: sat out";
      else if (result.at("outcome") == "no_contest")
        notice = result.at("rotation") == "both" ? "No contest: pair to back" : "No contest: replay";
      else {
        const std::string won = result.at("winner");
        const bool here = index(won) < int(ids.size());
        if (here) muw_rotation_rx_set_last(b, index(won)+1);
        if (here && result.at("outcome") == "quit") {
          const auto& old = result.at("pair");
          notice = name(old.at(old.at(0) == won ? 1 : 0)) + " left: ";
        }
        if (here) notice += name(won) + " wins";
      }
      tell(b, notice);
    }
    const bool in = local < int(line.size());
    if (this->phase() >= MU_ROT_PLAY && !phase && (recent.empty() || recent.at(0).at("round") != round))
      said = "Game ended early: not counted";
    else if (!in && mine() && !this->phase() && !sitting) said = "No Start in time: sitting out";
    else if (phase || (in && muw_rotation_rx_me(frame.data()) >= muw_rotation_rx_end(frame.data()))) said.clear();
    if (in) sitting = false;
    if (round != number) {
      actions.clear();
      ready = taken = queued = false;
      search = {};
      retiring = false;
    } else require(pair == fighters);
    refresh = !full && revision && next > revision + 1;
    revision = next;
    round = number;
    pair = fighters;
    started = s.at("started");
    frame = temp;
    lineup = mine() ? id + key : "";
    int sec = !mine() ? 10 : phase == MU_ROT_PLAY ? 30 : phase || mask ? 2 : 10;
    interval = milliseconds(sec * (accelerated() ? 40 : 1000));
    deadline = s.at("deadline").is_null() ? 0 : s.at("deadline").get<int64_t>();
  }

  void handoff(const json& response) {
    if (!ready || leaving) return;
    int local = muw_rotation_rx_me(frame.data());
    require(mine() && phase() == MU_ROT_SELECT && response.at("round") == round &&
            response.at("opponent_id") == pair.at(1-local));
    Matchmaking::MatchSearchSettings next;
    next.mode = Matchmaking::DIRECT;
    next.connect_code = target(response.at("connect_code"));
    auto& p = next.pair;
    p.local = local;
    p.round = round;
    p.lineup = lineup;
    auto binding = lineup + "/" + std::to_string(round);
    p.room.binding = host::http::sha256_hex(binding.data(), binding.size());
    p.room.proof = token(response.at("proof"));
    p.room.fingerprint = response.at("opponent_fingerprint").get<std::string>();
    require(std::regex_match(p.room.fingerprint, std::regex("[0-9a-f]{64}")));
    if (fixture()) {
      // Synthetic Direct codes route only to 127.0.0.1. No account lookup.
      require(next.connect_code.rfind("TEST#", 0) == 0);
      int port = std::stoi(next.connect_code.substr(5));
      require(port > 0 && port <= 65535);
      p.port[p.local] = Matchmaking::local_peer.local_port;
      p.port[1-p.local] = uint16_t(port);
      for (int i = 0; i < 2; ++i)
        p.name[i] = std::string(reinterpret_cast<const char*>(muw_rotation_rx_members_name(frame.data(), i)), 10).c_str();
    }
    search = std::move(next);
  }

  Action next_action() {
    if (leaving) return {"seat"};
    if (entry.is_object()) return {entry.contains("invite") ? "join" : "create"};
    if (recover) return {"resume"};
    if (refresh || Clock::now() >= expires) return {"poll"};
    if (!actions.empty()) {
      auto a = actions.front();
      actions.pop_front();
      return a;
    }
    // The host always has a code that works, also after taking over a room.
    if (muw_rotation_rx_me(frame.data()) == muw_rotation_rx_owner(frame.data()) && Clock::now() >= renew) {
      renew = Clock::time_point::max();
      return {"renew"};
    }
    if (ready && !taken && !search.pair.round && phase() == MU_ROT_SELECT) return {"handoff"};
    return {"poll"};
  }

  host::http::Request request(const Action& a) {
    host::http::Request req;
    req.log = false;
    req.allow_loopback_http = fixture();
    req.max_redirects = 0;
    req.max_bytes = 16384;
    req.keep_error_body = true;
    req.connect_ms = req.resolve_ms = req.send_ms = req.receive_ms = 4000;
    req.headers = {"Content-Type: application/json"};
    req.method = a.op == "seat" ? "DELETE" : "POST";
    req.url = url;
    json body = a.extra;
    if (id.empty()) {
      if (a.op == "join") req.url += "/join";
      body = entry;
    } else {
      req.headers.push_back("Authorization: Bearer " + bearer);
      req.url += "/" + id + "/";
      if (a.op == "poll") body["revision"] = refresh ? 0 : revision;
      else if (a.op != "resume") {
        body["seq"] = ++seq;
        if (a.op != "seat") {
          body["round"] = round;
          body["pair"] = pair;
          if (a.op != "handoff") body["op"] = a.op;
        }
      }
      req.url += body.contains("op") ? "action" : a.op;
    }
    req.body = body.dump();
    return req;
  }

  void fail(const std::string& why = "Room service error") {
    search = {};
    ready = false;
    muw_rotation_rx_set_error(frame.data(), 1);
    tell(frame.data(), why);
  }

  void received(const Action& a, const host::http::Response& r) {
    const auto now = Clock::now();
    if (a.op == "poll") polled = now;
    if (!r.ok()) {
      if (id.empty()) {
        if (r.status == 429) enter_after = now + seconds(std::max(r.retry_after, 1));
        else if (r.status < 300 || r.status >= 500) {
          wait = enter_after = now + backoff(entry_failures);
          failures = 1;
          return;
        }
        return fail(reason(r, true));
      }
      if (r.status == 401 || r.status == 404) return fail(reason(r, false));
      if (r.status == 429) {
        wait = now + seconds(std::max(r.retry_after, 1));
        if (a.op != "poll" && a.op != "handoff" && a.op != "resume") actions.push_front(a);
        return;
      }
      if (r.status == 409 || r.status == 403) {
        refresh = true;
        if (a.op == "handoff" || a.op == "ready") cancel();
        if (a.op == "cancel") retiring = false;
        return;
      }
      if (r.status && r.status < 500 && r.status >= 300) return fail();
      wait = now + backoff(failures);
      refresh = recover = true;
      // Resume and poll first. Only a still-ready seat in the same setup
      // can request the lost handoff again, with a new sequence number.
      if (a.op == "ready") cancel();
      else if (a.op == "result" || a.op == "start" || a.op == "cancel") actions.push_front(a);
      return;
    }
    auto result = json::parse(r.body);
    const int64_t server_time = result.at("server_time");
    failures = 0;
    if (id.empty()) {
      require(r.status == 201);
      entry = nullptr;
      entry_failures = 0;
      id = uuid(result.at("id"));
      me = uuid(result.at("member_id"));
      bearer = token(result.at("token"));
    } else require(r.status == 200);
    if (a.op == "resume") {
      bearer = token(result.at("token"));
      seq = std::max(seq, result.at("last_seq").get<int>());
      recover = false;
    }
    if (a.op == "create" || a.op == "renew") {
      code = invite(result.at("invite"));
      invite_until = 0;
    }
    if (a.op == "poll" && result.contains("revision")) require(!refresh && result.at("revision") == revision);
    else if (a.op != "handoff") snapshot(result.at("state"), a.op == "poll" && refresh);
    // Re-anchor on every success, even an unchanged poll. The PC wall clock may be wrong.
    expires = deadline ? now + milliseconds(deadline - server_time) : Clock::time_point::max();
    closes = now + milliseconds(closes_at - server_time);
    renew = closes <= now ? Clock::time_point::max() : code.empty() ? now : now + milliseconds(invite_until - server_time);
    if (a.op == "handoff" && now < expires) handoff(result);
    if (a.op == "resume") refresh = true;  // confirm the latest state before retrying an uncertain action
    if (a.op == "ready" && !retiring && mine() && (muw_rotation_rx_ready(frame.data()) & (1 << muw_rotation_rx_me(frame.data()))))
      ready = true;
    if (a.op == "cancel" && phase() == MU_ROT_IDLE) retiring = false;
    if (a.op == "resume" && !actions.empty() && actions.front().op == "start" &&
        std::find(started.begin(), started.end(), me) != started.end()) actions.pop_front();
    due = std::min(expires, now + interval + milliseconds(std::random_device{}() % (accelerated() ? 20 : 300)));
  }

  void press(unsigned op, int value) {
    if (op == MU_ROT_CANCEL) return cancel();
    // A press while only catching up waits for that poll. A new round drops it.
    if (!usable() && op != MU_ROT_RESULT && op != MU_ROT_START) return;
    if (actions.size() >= 12) return;
    auto b = frame.data();
    unsigned local = muw_rotation_rx_me(b);
    bool owner = local == muw_rotation_rx_owner(b);
    if (op == MU_ROT_READY && !sending_ready && mine() && !phase() && !ready && actions.empty() && !retiring) {
      queued = true;
    } else if (op == MU_ROT_WATCH && local < muw_rotation_rx_end(b)) {
      sitting = true;
      actions.push_back({"sit_out"});
    }
    else if (op == MU_ROT_LINE && local >= muw_rotation_rx_end(b)) actions.push_back({"rejoin"});
    else if (owner && op == MU_ROT_RENEW) actions.push_back({"renew"});
    else if (owner && !phase() && (op == MU_ROT_RULE || op == MU_ROT_LENGTH))
      actions.push_back({"edit", {{"stays", (op == MU_ROT_RULE ? value : muw_rotation_rx_loser(b)) ? "loser" : "winner"},
                                 {"best_of", op == MU_ROT_LENGTH ? value : muw_rotation_rx_length(b)}}});
    else if (taken && op == MU_ROT_PICK && value < 255) actions.push_back({"pick", {{"pick", value}}});
    else if (taken && op == MU_ROT_START && value < 2) {
      reverse = local ^ value;
      actions.push_back({"start"});
    } else if (taken && op == MU_ROT_RESULT) {
      auto outcome = value < 2 ? "win" : value < 4 ? "quit" : value == 255 ? "tie" : "desync";
      actions.push_back({"result", {{"outcome", outcome}, {"member_id", value < 4 ? pair.at((value & 1) ^ reverse) : json(nullptr)}}});
      ready = taken = false;
    }
  }
};

std::mutex mutex;
std::condition_variable wake;
std::shared_ptr<Seat> current;
std::deque<std::shared_ptr<Seat>> seats;
std::thread worker;
bool stopping;

void run() {
  std::unique_lock lock(mutex);
  for (;;) {
    if (seats.empty()) {
      if (stopping) return;
      wake.wait(lock);
      continue;
    }
    auto seat = seats.front();
    if (seat->leaving && seat->bearer.empty()) { seats.pop_front(); continue; }
    auto now = Clock::now();
    if (!seat->leaving && muw_rotation_rx_error(seat->frame.data())) { wake.wait(lock); continue; }
    if (now < seat->wait && !stopping) { wake.wait_until(lock, seat->wait); continue; }
    auto action = seat->next_action();
    if (action.op == "poll") {
      auto when = std::max(seat->refresh ? now : seat->due, seat->polled + (accelerated() ? milliseconds(70) : milliseconds(2000)));
      if (now < when) { wake.wait_until(lock, when); continue; }
    }
    try {
      seat->sending_ready = action.op == "ready";
      auto req = seat->request(action);
      lock.unlock();
      auto response = host::http::fetch(req);
      lock.lock();
      seat->sending_ready = false;
      if (action.op == "seat") {
        if (!stopping && response.status == 429)
          seat->wait = Clock::now() + seconds(std::max(1, response.retry_after));
        else seats.pop_front();
      } else seat->received(action, response);
    } catch (...) {
      if (!lock.owns_lock()) lock.lock();
      if (action.op == "seat") seats.pop_front();
      else if (action.op == "handoff") seat->cancel();
      else seat->fail();
    }
  }
}

void close() {
  std::lock_guard lock(mutex);
  if (current) {
    current->leaving = true;
    current->search = {};
    current.reset();
    wake.notify_one();
  }
}

void command(const uint8_t* p, std::vector<uint8_t>& reply, bool released) {
  unsigned op = muw_rotation_tx_op(p);
  const bool entering = op == MU_ROT_CREATE || op == MU_ROT_JOIN;
  if (entering) close();
  std::lock_guard lock(mutex);
  reply.assign(MUW_ROTATION_RX_SIZE, 0);
  auto refuse = [&](const std::string& why) {
    muw_rotation_rx_set_error(reply.data(), 1);
    tell(reply.data(), why);
  };
  const auto now = Clock::now();
  if (entering) {
    if (now < enter_after)
      return refuse("Try again in " + std::to_string(ceil<seconds>(enter_after - now).count()) + " s");
    std::string own, name;
    if (fixture()) {
      own = "TEST#" + std::to_string(Matchmaking::local_peer.local_port);
      if (auto n = host::test_env::automated_getenv("MELEE_TEST_ROTATION_NAME")) name = n;
    } else if (online::local_identity(&own, nullptr)) {
      name = online::local_nickname();
    }
    if (own.empty()) return refuse("Log in to Slippi first");
    try {
      target(own);
      auto seat = std::make_shared<Seat>();
      seat->url = online::config().rotation_url;
      require(endpoint(seat->url, Matchmaking::local_peer.enabled));
      if (!nickname(name)) name = "Player" + std::to_string(std::random_device{}() % 10000);
      seat->entry = {{"request_id", request_id()}, {"connect_code", own}, {"name", name}, {"build", "retail"}, {"version", MELEE_PORT_VERSION}};
      if (op == MU_ROT_JOIN)
        seat->entry["invite"] = seat->code = invite(std::string(reinterpret_cast<const char*>(muw_rotation_tx_invite(p)), 11));
      if (!worker.joinable()) { stopping = false; worker = std::thread(run); }
      seats.push_back(seat);
      current = seat;
    } catch (...) { return refuse("Wrong or expired code"); }
  }
  if (!current) return refuse("Room closed or timed out");
  auto& s = *current;
  if (op != MU_ROT_POLL && !entering && muw_rotation_tx_round(p) == s.round)
    s.press(op, muw_rotation_tx_value(p));
  if (s.queued && released && s.synced()) {
    s.queued = false;
    s.actions.push_back({"ready"});
    wake.notify_one();
  }
  std::copy(s.frame.begin(), s.frame.end(), reply.begin());
  if (!muw_rotation_rx_error(reply.data())) {
    // Answer Start at once, before the service does.
    if (s.queued || s.sending_ready || (!s.actions.empty() && s.actions.front().op == "ready"))
      muw_rotation_rx_set_ready(reply.data(), muw_rotation_rx_ready(reply.data()) | 1 << muw_rotation_rx_me(reply.data()));
    if (s.failures) tell(reply.data(), "No answer: trying again");
    else if (s.closes < now + minutes(5))
      tell(reply.data(), "Room closes in " + std::to_string(std::max<int64_t>(0, ceil<minutes>(s.closes - now).count())) + " min");
    else if (!s.said.empty()) tell(reply.data(), s.said);
    if (!s.phase() && s.pair.size() == 2 && s.expires > now && s.expires < now + minutes(4))
      muw_rotation_rx_set_left(reply.data(), unsigned(ceil<seconds>(s.expires - now).count()));
  }
  if (s.synced() && s.search.pair.round) muw_rotation_rx_set_handoff(reply.data(), 1);
  if (s.retiring) muw_rotation_rx_set_phase(reply.data(), MU_ROT_IDLE);
  if (op != MU_ROT_POLL) wake.notify_one();
}
} // namespace rooms

bool hosted() {
  const auto& cfg = online::config();
  return cfg.rotation_hosted && !cfg.rotation_port && rooms::endpoint(cfg.rotation_url, Matchmaking::local_peer.enabled);
}

bool active() {
  std::lock_guard lock(rooms::mutex);
  return !!rooms::current;
}

bool keep(const std::string& lineup) {
  std::lock_guard lock(rooms::mutex);
  auto& s = rooms::current;
  return s && !s->retiring && !muw_rotation_rx_error(s->frame.data()) && s->lineup == lineup;
}

bool synchronized(unsigned round) {
  std::lock_guard lock(rooms::mutex);
  auto& s = rooms::current;
  return s && s->synced() && s->taken && unsigned(s->round) == round;
}

bool take(Matchmaking::MatchSearchSettings& search) {
  std::lock_guard lock(rooms::mutex);
  auto& s = rooms::current;
  if (!s || !s->synced() || !s->ready || s->taken || !s->search.pair.round) return false;
  search = std::move(s->search);
  s->search = {};
  s->taken = true;
  return true;
}

void shutdown() {
  close();
  {
    std::lock_guard lock(rooms::mutex);
    rooms::stopping = true;
    rooms::wake.notify_one();
  }
  if (rooms::worker.joinable()) rooms::worker.join();
}
} // namespace slippi::rotation
