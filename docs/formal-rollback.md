# The rollback model checker

Exhaustively explores event orders in a small match window against the **production** rollback code,
checking safety and liveness across every reachable state.

Files: `sourceport/game/tests/formal/rollback_model.cpp` (search, rules, host fixtures, CLI flags in
`main()`), `rollback_model_game.c` (game half), `tools/formal/extract_rollback_host.py` (cuts
production functions by exact first line — `PIECES` table), and test registrations in
`sourceport/game/CMakeLists.txt`.

## What runs

Two to four peers in one process play a toy game whose state mixes in every port's pad. Compiled whole:
`shim/mu_online.c`, `mu_net/input_transport.cpp`, `slippi_netplay_receive.h`, `slippi_time_sync.h`.
Extracted unchanged at build time (`PIECES`): decomp scene loop/pad timer (`lb_0195.c`, `controller.c`,
`gmscene.c`), Slippi netplay/online (`slippi_net.cpp`, `slippi_online.cpp`), and direct session
(`mu_net/rollback_session.cpp`).

- `--host slippi` (2-4 peers), `--host direct` (2 peers), `--host both` (compares both hosts after
  every step; `--strict` also compares final frame and guesses).
- Modeled: packet delivery/reordering/duplication/loss, clock gaps, late/doubled pad timers,
  disconnects, corrupted state, and the 7-slot snapshot pool.

## Rules checked

1. Every final frame ran with the real pads every player sent.
2. Every frame ran with the local pad sent for it; pads go out in order, never two pads for one frame.
3. A final frame is never re-run with different pads.
4. Rollback never exceeds 7 frames and never requests an evicted snapshot.
5. Every frame starts from the state left by its predecessor's last run.
6. Snapshots match the engine frame; final frame never exceeds the engine frame.
7. No desync, checksum mismatch, or disconnect without an injected fault.
8. Every injected state fault is detected by every peer.
9. The raw pad queue never overflows; no frame runs without a pad sample.
10. With `--stall-clock`: input wait disconnects after 7 s (30 s before a peer's first frame), not before.
11. Liveness: draining in-flight packets with no new faults lets every peer finish the window with
    matching final pads.

## Running and triaging failures

- Quick tier (~30 s): `python tools/run_tests.py quick --build` (`rollback_model_*`).
- Deep tier (minutes, up to ~1 GB/worker): `python tools/run_tests.py formal --build` (`rollback_deep_*`).
- Manual run: `build-gcc/mu_rollback_model_test.exe` (flags parsed in `rollback_model.cpp` `main()`;
  a failure prints the shortest trace and a `--trace` replay command).

When a test fails:
- **`violated: ...`**: real rule break — fix the bug and keep the `--prefix` trace as a test, or update
  both this doc and `check_world` if the rule intentionally changed.
- **`the two hosts differ`**: Slippi and direct diverged — decide which is right.
- **`N states were expected`**: behavior changed inside the bounds. Log-only fields in `MuOnlineState`
  belong in `rm_canonicalize`; otherwise inspect the change and update `--states`.
- **`finding_*` fails**: the tracked finding was fixed (or wording changed) — drop `--expect` and keep
  as a normal test.
- **`extract_rollback_host.py` fails**: a production function was renamed or split — update `PIECES`
  and the fixture in `rollback_model.cpp`.

## Not covered / invariants

Not covered: direct handshake/encryption/transcript/rematch, dropouts in 3-4 player matches, early
inputs/suggestions, ranked quality rules, the real snapshot engine (`port_native_savestate`), ENet,
real time, intra-retrace threading.

Known invariants: before frame 76 a frame is final without the peer's pad only because pads before
frame 78 are forced to zero on both sides. The 7-frame prediction horizon and 7 snapshot slots must
change together.

For a manual search, use `--frames N --base N --delay N --capacity N --acks N` to set the
window and queue bounds (`--acks 0` delivers acks immediately). `--prefix "A B a >"`
steps peers A and B, changes A's pad on its next retrace, then delivers to B. Uppercase A–D
retrace, lowercase a–d retrace with a pad change, `<` delivers to A, and a numeric suffix
repeats a step. Use `--plant 1` (changed pad) or `--plant 2` (six snapshot slots) to
exercise fault detection. No unresolved cross-host findings remain from the December 2026
comparison; the fixed schedules are the normal `hosts_*` tests.
