# Early inputs

Online, a button or stick change right after a poll normally waits almost a frame before being sent,
causing the peer to mispredict in between. Early inputs send meaningful controller changes as soon as
they happen, stamped with the exact target pad frame; the peer predicts from them until the confirmed
pad arrives. Confirmed pads always decide simulation, replays, and checksums.

**Early inputs** defaults to on (`early_inputs3` in `port-settings.ini`; test overrides
`MELEE_EARLY_INPUTS=0|1`, `MELEE_EARLY_ROLLBACK=1`, `MELEE_TEST_EARLY_LIE=1`,
`MELEE_EARLY_GUARD_MS=N`). Early rollback on a contradicting early pad adds rollbacks of its own and
stays opt-in unless measurements justify it.

## Credit

Based on Arte's subframe rollback (JulienBernard3383279, the Kristal build and the "Subframe rollback"
draft for Slippi's Dolphin). His input timing dispersion reduction and audio latency work (timer-driven
exclusive WASAPI, immediate audio DMA forwarding) also shaped the port's input and audio paths.

## Design rules

- **Thresholds and follow-ups:** defined in `port/runtime/host/early_input_rules.h` (measurement switch
  `MELEE_EARLY_RULES` in `port/runtime/host/early_input.cpp`). Once a stick crosses a threshold for
  frame F, further byte changes before F's poll are sent at most every 2 ms because prediction checks
  exact stick bytes.
- **Exact target frame:** the host owns the poll, so changes after poll F target `last_sent + 1` (or
  `+ 2` between reading a poll and sending its pad via `note_poll`).
- **Trust:** `sourceport/game/shim/mu_online.c` scores peer accuracy after 24 early predictions; if
  over half are wrong, that peer's early pads are ignored for the rest of the match.
- **Transports:** Slippi (`port/runtime/hle/slippi_net.cpp`, 0xE0 capability bit 0, message 0xE1 —
  never sent to stock Slippi or peers without the bit) and `mu_net` (SAMPLE 0x14, revision 2;
  [mu-net-protocol.md](mu-net-protocol.md#16-early-inputs-revision-2)).

## Measurement and interpretation

- An input byte change after a skipped poll is resent if it differs from what the receiver holds.
  The receiver replaces earlier suggestions for the same frame and drops confirmed frames. Guesses
  use the newest suggestion no later than the frame being predicted.
- Use `MELEE_TEST_EARLY_LIE=1` to exercise peer distrust. `MELEE_EARLY_GUARD_MS=N` is a
  measurement-only guard against sends just before a nominal 60 Hz poll. Online stalls move that
  poll, so the guard defaults off. Early rollback also stays off unless measurements justify
  the extra rolls it can trigger.
- Compare game log `predictions compared / wrong` with the transport's `early inputs` summary.
  `changes` counts changes handed to transport; `packets` counts sends. Check rollback counts separately.

## Tests

- `port_early_input` (`port/tests/early_input_test.cpp`) and `port_mu_net` (`port/tests/mu_net_test.cpp`).
- Loopback pairs: `tools/online_pair.py`, `tools/online_quad.py` (with `MELEE_NET_LAG_MS`,
  `MELEE_TEST_EARLY_LEAD_MS=N`, and `MELEE_TEST_NO_BUILD_MESSAGE=1` for stock-peer safety), and
  `tools/p2p_pair.py --lag-ms`.
