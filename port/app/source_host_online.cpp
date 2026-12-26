// Online gameplay, online test matches, character select options, and Slippi menu switches.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "squad_test_spec.h"
#include "mu_wire.gen.h"

namespace source_port {
namespace host_internal {
// --online-test ranked plays one whole best-of-3 set: after each game the harness
// locks the same character in again, and the run ends once the set's room is done.
constexpr int32_t kGameModeDebugVs = 0x0E;   // GM_DEBUG_VS: the harness's (and Slippi playback's) major

// The harness and a lobby can request a match before the online menus have started.
int32_t h_online_test_match(MuOnlineMatch* out) {
  // A peer-to-peer session (--p2p-*, source_p2p.cpp) requests a match without matchmaking.
  const host::netplay::MatchRequest request = host::netplay::match_request();
  if (request.requested) {
    if (!g_online_test_started) {
      g_online_test_started = true;
      host::log("netplay: the game enters a requested match (mode %d, pad port %d)", request.mode, request.local_port);
    }
    if (out) {
      std::memset(out, 0, sizeof *out);
      out->mode = (uint8_t)request.mode;
      out->local_port = (uint8_t)(request.local_port & 3);
    }
    return request.harness ? 1 : 2;
  }
  const auto& lobby = slippi::online::config();
  const bool from_lobby = !lobby.lobby_code.empty();
  if (g_online_test_mode < 0 && !from_lobby) return 0;
  const int mode = from_lobby ? 2 : g_online_test_mode;
  const uint8_t character = from_lobby ? (uint8_t)lobby.lobby_character : g_online_test_character;
  if (!g_online_test_started) {
    g_online_test_started = true;
    std::string error;
    // Tests: MELEE_ONLINE_TEST_CODE names the opponent of a harness Direct match.
    const char* test_code = host::test_env::getenv("MELEE_ONLINE_TEST_CODE");
    // Teams solo queue requires an empty code, including when a Direct test code is set.
    const std::string connect_code = from_lobby ? lobby.lobby_code : mode == 3 ? "" : test_code ? test_code : "PEER#001";
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    // Replace only the menu/CSS actions. Game-side selection sends the real lineup command
    // and computes the real disc budget before native_start_match uses the normal search.
    if (!from_lobby && g_online_test_squad.count) {
      int32_t picks[9] = {g_online_test_squad.count};
      for (unsigned i = 0; i < g_online_test_squad.count; ++i) {
        picks[1 + 2*i] = g_online_test_squad.members[i].kind;
        picks[2 + 2*i] = g_online_test_squad.members[i].color;
      }
      if (!g_game.practice || g_game.practice(MU_SQUAD_TEST_SETUP, picks,
                                             1 + 2*g_online_test_squad.count) != 0) {
        host::log("squad: cancel: harness lineup/budget preparation failed");
        host::request_exit(2);
        return 0;
      }
    }
    // The test driver skips character select. Teams checks the local offer
    // before searching, earlier than the first match scene's roster refresh.
    if (mode == 3 && character >= kRetailPlayableFighters) publish_roster();
    if (slippi::online::native_start_match(mode, connect_code, character,
                                           g_online_test_color, &error))
      host::log("online launch: searching (mode %d, character %u, color %u)", mode,
                character, g_online_test_color);
    else {
      host::log("online test: matchmaking did not start: %s", error.c_str());
      if (from_lobby) host::request_exit(2);
    }
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    // Negative fixture: submit an invalid second lineup through the SAME game/host command.
    // Search keeps the valid squad ticket; lock-in then cancels on the production protocol path.
    if (!from_lobby && g_online_test_squad.count && g_online_test_squad_cancel) {
      const uint8_t invalid[] = {1, 1, 26, 0}; // invalid external character
      uint8_t response[MU_SLIPPI_RESPONSE_CAPACITY];
      uint32_t got = 0;
      h_slippi_command(MU_SQUAD_COMMAND, invalid, sizeof invalid, response, sizeof response, &got);
    }
  } else if (mode == 0 && !from_lobby) {
    // Ranked: the match scene again after a game of the set; the next game needs a lock-in.
    if (slippi::online::native_ranked_next_game(character, g_online_test_color))
      host::log("online test: ranked, locked in for the set's next game");
  }
  if (out) {
    std::memset(out, 0, sizeof *out);
    out->mode = (uint8_t)mode;
    out->local_port = 0;
  }
  return from_lobby ? 2 : 1; // ABI: 1 = diagnostic harness, 2 = user-approved lobby match.
}

// Slippi's online flow is game mode 8, asked of the game itself (practice bridge, scene query).
bool native_online_mode() {
  if (!g_game.practice) return false;
  int32_t scene[2] = {0, 0};
  return g_game.practice(MU_PRACTICE_SCENE, scene, 2) == 0 && scene[0] == 8;
}

// MU_CMD_ONLINE_OPTION, from h_slippi_command (source_host.cpp).
bool online_option_command(const uint8_t* p, uint32_t size, std::vector<uint8_t>& reply) {
  // With two bytes: an online select option (shim/mu_online_options.c), its number and the
  // new value (0xFF only asks). The answer: the value now, and whether the select offers it
  // (not in a Vanilla run or a replay). Option 0 is local only; option 1 (Items) reaches the
  // match only as every player's game agrees on it.
  const bool available = !host::gameplay::vanilla_only() && !host::options.vanilla_game && !g_replaying;
  const unsigned option = muw_online_option_tx_option(p);
  const unsigned asked = muw_online_option_tx_value(p);
  if (option == MUW_ONLINE_OPTION_OP_OPPONENT_SKINS) {   // opponents' skins (the "opponentskins" setting): where they apply, three values
    // 0 off, 1 everywhere, 2 Direct and Teams only (host::skins::Scope). The answer is the setting
    // itself, not whether it applies in this session's mode: the row shows what the player chose.
    if (available && asked <= 2 && (host::skins::Scope)asked != host::skins::scope()) {
      host::skins::set_scope((host::skins::Scope)asked);
      host::log("online options: opponents' skins %s (from the character select)", host::skins::scope_name(host::skins::scope()));
      gx::RenderOptions::live_online_option_changes().fetch_add(1);
    }
    uint8_t out[2] = {};
    muw_online_option_rx_set_value(out, (unsigned)host::skins::scope());
    muw_online_option_rx_set_available(out, available ? 1u : 0u);
    reply.assign(out, out + 2);
  }
  else if (option == MUW_ONLINE_OPTION_OP_CHAT || option == MUW_ONLINE_OPTION_OP_RANK_DISPLAY) {
    auto& settings = slippi::online::config().chat_settings;
    const bool chat = option == MUW_ONLINE_OPTION_OP_CHAT;
    int value;
    if (!g_replaying && asked <= (chat ? 2u : (unsigned)MU_RANK_SHOW_BOTH)) {
      value = (int)asked;
      const int previous = chat ? settings.set_chat(value) : settings.set_rank_display((int)asked);
      if (previous != value) gx::RenderOptions::live_online_option_changes().fetch_add(1);
    } else {
      const auto current = settings.snapshot();
      value = chat ? current.chat : current.rank_display;
    }
    uint8_t out[2] = {};
    muw_online_option_rx_set_value(out, (unsigned)value);
    muw_online_option_rx_set_available(out, !g_replaying ? 1u : 0u);
    reply.assign(out, out + 2);
  }
  else if (option == MUW_ONLINE_OPTION_OP_ITEMS || option == MUW_ONLINE_OPTION_OP_AUTO_LCANCEL) {   // Items and Auto L-cancel (Direct and Teams)
    const bool items = option == MUW_ONLINE_OPTION_OP_ITEMS;
    auto& saved = items ? slippi::online::config().items : slippi::online::config().auto_lcancel;
    // Character select knows its mode before the player enters a code and starts a connection.
    const int mode = size == MUW_ONLINE_OPTION_WITH_MODE_TX_SIZE ? (int)muw_online_option_with_mode_tx_mode(p)
                                                                 : slippi::online::session_mode();
    if (available && asked <= 1) {
      const bool was = saved.load();
      const bool set = items ? slippi::online::set_items_choice(asked != 0) :
                               slippi::online::set_auto_lcancel_choice(mode, asked != 0);
      if (set && was != saved.load())
        gx::RenderOptions::live_online_option_changes().fetch_add(1);
    }
    const auto o = items ? slippi::online::items_option() : slippi::online::auto_lcancel_option(mode);
    const bool shown = available && o.status != slippi::online::ITEMS_OTHER_MODE;
    uint8_t out[5] = {};
    muw_online_option_rx_set_value(out, o.choice && o.status != slippi::online::ITEMS_UNSUPPORTED ? 1u : 0u);
    muw_online_option_rx_set_available(out, shown ? 1u : 0u);
    muw_online_option_rx_set_status(out, (unsigned)o.status);
    muw_online_option_rx_set_blocker(out, (unsigned)(o.blocker + 1));
    muw_online_option_rx_set_locked(out, o.locked ? 1u : 0u);
    reply.assign(out, out + 5);
  }
  else if (option == MUW_ONLINE_OPTION_OP_SQUAD) {   // 2: Squad Strike in Direct (the "onlinesquad" setting), answered as Items: shown
    // or not and the choice in effect come from squad_offered() (a Vanilla run: not shown, Off is sent)
    // The sixth byte tells the picker whether both builds can play repeats.
    if (available && asked <= 1) {
      const bool was = slippi::online::config().squad.load();
      if (slippi::online::set_squad_choice(asked != 0) && was != slippi::online::config().squad.load())
        gx::RenderOptions::live_online_option_changes().fetch_add(1);
    }
    const slippi::online::ItemsOption o = slippi::online::squad_option();
    const bool shown = available && o.status != slippi::online::ITEMS_OTHER_MODE;
    uint8_t out[MUW_ONLINE_OPTION_RX_SIZE] = {};
    muw_online_option_rx_set_value(out, o.choice && o.status != slippi::online::ITEMS_UNSUPPORTED ? 1u : 0u);
    muw_online_option_rx_set_available(out, shown ? 1u : 0u);
    muw_online_option_rx_set_status(out, (unsigned)o.status);
    muw_online_option_rx_set_blocker(out, (unsigned)(o.blocker + 1));
    muw_online_option_rx_set_locked(out, o.locked ? 1u : 0u);
    muw_online_option_rx_set_repeats(out, shown && slippi::online::squad_repeats_allowed() ? 1u : 0u);
    reply.assign(out, out + MUW_ONLINE_OPTION_RX_SIZE);
  }
  return true;
}

// MU_CMD_CHAT_TICKET, from h_slippi_command (source_host.cpp): no payload. The reply is the schema's
// revision (big-endian) and changes with every match ticket (0 with none);
// mu_slippi_chat.c reloads its phrase table when it changes. Not answered in a replay.
bool chat_ticket_command(uint32_t size, std::vector<uint8_t>& reply) {
  if (g_replaying || size != 0) return false;
  uint8_t bytes[MUW_CHAT_TICKET_RX_SIZE] = {};
  muw_chat_ticket_rx_set_revision(bytes, slippi::online::chat_ticket_revision());
  reply.assign(bytes, bytes + sizeof bytes);
  return true;
}

// MU_CMD_ONLINE_CONTENT, from h_slippi_command (source_host.cpp): custom fighters online
// (host/online_fighters.h, docs/online-custom-content.md). An op byte first.
//   0: the online select screen's line about this player's own pick. Reply: spinner (0/1), then the
//      text (at most 60).
//   1: which installed fighters a select screen shows, and which of them may be picked now. Reply:
//      online allowed (0/1), the bits of the roster fighters the online select shows (u32 BE), the
//      bits of every installed one (u32 BE), the bits of the shown ones every player in the session
//      has (u32 BE; the rest are greyed out).
//   2 k: the line for roster fighter k while it is greyed out ("P2 does not have Slippy installed.").
bool online_content_command(const uint8_t* p, uint32_t n, std::vector<uint8_t>& reply) {
  namespace of = host::online_fighters;
  if (n < 1) return true;
  const unsigned op = muw_online_content_own_pick_tx_op(p);
  if (op == MUW_ONLINE_CONTENT_OP_OWN_PICK) {
    bool spinner = false;
    std::string text = of::line(&spinner);
    if (text.size() > 60) text.resize(60);
    uint8_t head[MUW_ONLINE_CONTENT_OWN_PICK_RX_SIZE] = {};
    muw_online_content_own_pick_rx_set_spinner(head, spinner ? 1u : 0u);
    reply.assign(head, head + 1);
    reply.insert(reply.end(), text.begin(), text.end());
  } else if (op == MUW_ONLINE_CONTENT_OP_ROSTER_BITS) {
    const bool allowed = !g_replaying && of::enabled() && of::roster_usable();
    const uint32_t offered = allowed ? of::offered_online() : 0u;
    const uint32_t installed = of::installed_mask();
    const uint32_t selectable = allowed ? of::selectable_mask() & offered : 0u;
    uint8_t out[MUW_ONLINE_CONTENT_ROSTER_BITS_RX_SIZE] = {};
    muw_online_content_roster_bits_rx_set_allowed(out, allowed ? 1u : 0u);
    muw_online_content_roster_bits_rx_set_offered(out, offered);
    muw_online_content_roster_bits_rx_set_installed(out, installed);
    muw_online_content_roster_bits_rx_set_selectable(out, selectable);
    reply.assign(out, out + sizeof out);
  } else if (op == MUW_ONLINE_CONTENT_OP_GREY_REASON && n == MUW_ONLINE_CONTENT_GREY_REASON_TX_SIZE) {
    std::string text = of::reason(muw_online_content_grey_reason_tx_fighter(p));
    if (text.size() > 60) text.resize(60);
    reply.insert(reply.end(), text.begin(), text.end());
  }
  return true;
}

}  // namespace host_internal


// --match <stage>:<p1>[:<p2>...], each player <kind>[/c<level>][/x<costume>], all numbers decimal
// or 0x-hex. For example "0x14:9:12/c9" is Onett, one human, one level 9 CPU.
bool set_online_test(const char* spec) {
  std::string s = spec ? spec : "";
  std::string mode = s.substr(0, s.find(':'));
  int id = mode == "ranked" ? 0 : mode == "unranked" ? 1 : mode == "direct" ? 2 : mode == "teams" ? 3 : -1;
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  if (mode == "squad") {
    MuSquadSide lineup{};
    if (s.size() < 7 || !slippi::squad_test::parse(s.c_str() + 6, &lineup)) return false;
    g_online_test_squad = lineup;
    g_online_test_mode = 1; // Unranked, exactly the Squad row's mode
    g_online_test_character = lineup.members[0].kind;
    g_online_test_color = lineup.members[0].color;
    return true;
  }
  g_online_test_squad = {};
  if (id < 0) return false;
  int character = 2, color = 0;
  size_t colon = s.find(':');
  if (colon != std::string::npos) {
    char* end = nullptr;
    character = (int)std::strtol(s.c_str() + colon + 1, &end, 10);
    if (end && *end == ':') color = (int)std::strtol(end + 1, &end, 10);
    if (!end || *end != '\0' || character < 0 || character > 255 || color < 0 || color > 5) return false;
  }
  g_online_test_mode = id;
  g_online_test_character = (uint8_t)character;
  g_online_test_color = (uint8_t)color;
  return true;
}

// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
bool check_squad_test(bool local_peer, bool invalid_lineup, bool net_delay) {
  if ((g_online_test_squad.count || invalid_lineup || net_delay) && !local_peer) return false;
  if ((invalid_lineup || net_delay) && !g_online_test_squad.count) return false;
  g_online_test_squad_cancel = invalid_lineup;
  return true;
}

void set_slippi_menus(bool on) { g_slippi_menus_requested = on; }
void set_resume_online() { g_resume_online = true; }

}  // namespace source_port
