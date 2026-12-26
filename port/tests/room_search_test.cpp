// Exercise the production room worker with an in-memory HTTP service and queue.
// No sockets, profiles, STUN or version service are linked into this test.
#include "slippi_rotation.h"
#include "room_ticket.h"
#include "http_client.h"
#include "sha256.h"
#include "test_env.h"
#include "mu_wire.gen.h"
#include <nlohmann/json.hpp>
#include <cstdio>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "room test failed at %d\n", __LINE__); std::abort(); } } while (0)
using json = nlohmann::json;
using namespace slippi;
using namespace std::chrono_literals;
namespace slippi {
Matchmaking::LocalPeer Matchmaking::local_peer{};
std::string utf8_to_shiftjis(const std::string& s) { return s; }
std::string shiftjis_to_utf8(const std::string& s) { return s; }
namespace online {
Config& config() { static Config cfg; return cfg; }
std::string local_nickname() { std::abort(); }
bool local_identity(std::string*, std::string*) { std::abort(); }
}
namespace rotation {
void close();
namespace rooms { void command(const uint8_t*, std::vector<uint8_t>&, bool); void close(); }
void close() { rooms::close(); }
}
}

const std::string root = "http://127.0.0.1:45100/api/rooms";
const std::string a = "00000000-0000-4000-8012-00000000000a", b = "00000000-0000-4000-8012-00000000000b";
const std::string bearer(43, 'x');
std::atomic<int> external{}, claims{}, leaves{}, reports{}, cancels{}, joins{};
std::atomic<bool> late{}, release{};
std::atomic<int> resumes{}, lost_claims{}, polls{}, playing_cancels{};
const int64_t now = 1700000000000;
namespace host::http {
std::string sha256_hex(const void* p, size_t size) { return host::sha256_hex(static_cast<const uint8_t*>(p), size); }
Response fetch(const Request& req) {
  if (req.url.find(root) != 0 || req.max_redirects != 0 || req.log) ++external;
  static int revision = 1, round = 1, seq = 0;
  static std::string phase = "idle";
  auto body = json::parse(req.body);
  auto reply = [](json data, int status = 200) {
    Response r;
    data["server_time"] = now;
    r.status = status;
    r.body = data.dump();
    return r;
  };
  auto lost = [](int status) {
    Response r;
    r.error = Error::Dropped;
    r.status = status;  // headers received, body lost
    return r;
  };
  static std::string first_entry, auth = bearer;
  json result;
  bool entry = req.url == root || req.url == root+"/join";
  if (entry) {
    CHECK(req.headers.size() == 1 && body["connect_code"] == "TEST#45101");
    if (req.url == root) {
      if (first_entry.empty()) { first_entry = req.body; return lost(201); }
      CHECK(req.body == first_entry);
    } else CHECK(body["invite"] == "00001-100A2");
    auth = bearer;
    result = {{"id",a},{"member_id",a},{"token",bearer},{"invite","00001-00002"}};
    if (late) {
      ++joins;
      while (!release) std::this_thread::sleep_for(1ms);
    }
    seq = 0;
  } else {
    CHECK(req.headers.at(1) == "Authorization: Bearer "+auth);
    if (req.url == root+"/"+a+"/resume") {
      if (++resumes == 1) return lost(200); // old token must survive
      auth = std::string(43,'y');
      result = {{"token",auth},{"last_seq",seq}};
    } else if (body.contains("revision")) {
      if (++polls == 1) ++revision; // replace the expiring idle deadline
      else if (body["revision"] == revision) return reply({{"revision", revision}});
      else CHECK(body["revision"] == 0);
    } else {
      CHECK(body.at("seq") > seq);
      seq = body.at("seq");
      if (req.method == "DELETE") { ++leaves; return reply({{"state",nullptr}}); }
      CHECK(body.at("round") == round && body.at("pair") == json::array({a,b}));
      if (req.url == root+"/"+a+"/handoff") {
        if (round == 1 && ++lost_claims == 1) return lost(200);
        ++claims;
        return reply({{"round",round},{"opponent_id",b},{"connect_code","TEST#45102"},
                      {"proof",bearer},{"opponent_fingerprint",std::string(64,'a')}});
      }
      ++revision;
      if (body["op"] == "ready") phase = "setup";
      else if (body["op"] == "start") phase = "playing";
      else {
        if (body["op"] == "result") {
          CHECK(body["member_id"] == (reports == 0 ? a : b));
          CHECK(body["outcome"] == (reports == 0 ? "win" : "quit"));
          ++reports;
        } else {
          CHECK(body["op"] == "cancel");
          if (phase == "playing") ++playing_cancels;
          else ++cancels;
        }
        ++round;
        phase = "idle";
      }
    }
  }
  auto member = [](std::string id) { return json{{"id",id},{"name","Guest"},{"wins",0},{"streak",0},{"pick",nullptr}}; };
  result["state"] = {{"revision",revision},{"round",round},{"members",{member(a),member(b)}},{"pair",{a,b}},
                     {"line",{a,b}},{"stands",json::array()},{"host",a},{"best_of",1},{"stays","winner"},
                     {"score",{0,0}},{"phase",phase},{"ready",phase == "idle" ? json::array() : json::array({a,b})},
                     {"deadline",now + (entry ? 15 : 90000)},{"started",json::array()},{"recent",json::array()}};
  return reply(result, entry ? 201 : 200);
}
}

int main() {
  host::test_env::automated = true;
  _putenv_s("MELEE_TEST_ROTATION_FAST", "1");
  auto& cfg = online::config();
  CHECK(host::test_env::agent_copy() && !rotation::hosted());
  cfg.rotation_hosted = true;
  for (const auto& url : {"", "https://example.invalid/api/rooms", "http://127.0.0.1:1@example.invalid/api/rooms"}) {
    cfg.rotation_url = url;
    CHECK(!rotation::hosted());
  }
  Matchmaking::local_peer.enabled = true;
  Matchmaking::local_peer.local_port = 45101;
  cfg.rotation_url = root;
  CHECK(rotation::hosted());
  std::vector<uint8_t> state;
  auto send = [&](unsigned op, unsigned value = 0, bool released = true) {
    uint8_t req[MUW_ROTATION_TX_SIZE]{};
    muw_rotation_tx_set_op(req, op);
    muw_rotation_tx_set_value(req, value);
    std::memcpy(muw_rotation_tx_invite_mut(req), "OoooI-l00a2", 11);
    if (!state.empty()) muw_rotation_tx_set_round(req, muw_rotation_rx_round(state.data()));
    rotation::rooms::command(req, state, released);
    CHECK(!muw_rotation_rx_error(state.data()));
  };
  auto until = [&](auto predicate) {
    auto deadline = std::chrono::steady_clock::now()+5s;
    while (!predicate()) {
      CHECK(std::chrono::steady_clock::now() < deadline);
      std::this_thread::sleep_for(2ms);
      send(MU_ROT_POLL);
    }
  };
  send(MU_ROT_CREATE);
  until([&] { return muw_rotation_rx_round(state.data()) == 1; });
  // Deadline is 15 ms away by the service clock, far earlier than the
  // accelerated 400 ms idle poll and unrelated to this computer's date.
  auto entered = std::chrono::steady_clock::now();
  until([&] { return muw_rotation_rx_revision(state.data()) == 2; });
  CHECK(std::chrono::steady_clock::now() - entered < 350ms);
  Matchmaking::MatchSearchSettings search;
  int searches = 0, dials = 0;
  auto mock_queue = [&](bool wrong) {
    if (!rotation::take(search)) return;
    ++searches;
    CHECK(search.mode == Matchmaking::DIRECT && search.connect_code == "TEST#45102");
    UserInfo me, other;
    me.uid = "self"; me.port = 2; me.connect_code = "TEST#45101";
    other.uid = "other"; other.port = 1; other.connect_code = wrong ? "WRONG#1" : search.connect_code;
    Matchmaking::ParsedTicket t;
    t.ok = true; t.players = {other,me}; t.local_player_index = 1;
    if (rotation::ticket_ok(t, me, search.connect_code)) ++dials;
    CHECK(!rotation::retry_connection(search, false));
    t.players[1].uid = "different";
    CHECK(!rotation::ticket_ok(t, me, search.connect_code));
    t.players = {me,other,other};
    CHECK(!rotation::ticket_ok(t, me, search.connect_code));
  };
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 30; ++j) { send(MU_ROT_POLL); mock_queue(false); }
    CHECK(searches == i && claims == i);
    send(MU_ROT_READY, 0, false);
    for (int j = 0; j < 5; ++j) send(MU_ROT_POLL, 0, false);
    CHECK(claims == i);
    until([&] { return muw_rotation_rx_handoff(state.data()); });
    mock_queue(!i);
    CHECK(dials == i && rotation::synchronized(i+1));
    for (int j = 0; j < 30; ++j) mock_queue(false);
    CHECK(searches == i+1);
    if (!i) send(MU_ROT_CANCEL);
    else {
      send(MU_ROT_START, 1); // reversed seats
      until([&] { return muw_rotation_rx_phase(state.data()) == MU_ROT_PLAY; });
      send(MU_ROT_RESULT, i == 1 ? 1 : 2);
    }
    until([&] { return muw_rotation_rx_round(state.data()) == i+2; });
  }
  CHECK(resumes == 2 && lost_claims == 2);
  send(MU_ROT_READY);
  until([&] { return muw_rotation_rx_handoff(state.data()); });
  mock_queue(false);
  send(MU_ROT_START, 1);
  until([&] { return muw_rotation_rx_phase(state.data()) == MU_ROT_PLAY; });
  send(MU_ROT_CANCEL);
  until([&] { return muw_rotation_rx_round(state.data()) == 5; });
  CHECK(playing_cancels == 1 && searches == 4 && dials == 3);
  rotation::close();
  late = true;
  send(MU_ROT_JOIN);
  until([&] { return joins == 1; });
  rotation::close();
  release = true;
  rotation::shutdown();
  CHECK(leaves == 2 && reports == 2 && cancels == 1 && external == 0);
  std::puts("4 Starts, 4 searches, 3 lost replies recovered, 1 play canceled, 1 wrong opponent refused, 2 reversed results, 2 leaves, 0 external attempts");
}
