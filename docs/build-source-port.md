# Building the Source Port

The Source Port has two components: `melee_game.dll`, compiled from the Melee decomp
and native shims with MinGW-w64 GCC 14+, and `melee_source.exe`, compiled with MSVC.
Game data comes from your own NTSC 1.02 ISO.

Initialize the pinned public decomp and apply the released native adaptations:

```powershell
git submodule update --init sourceport/extern/melee
python tools/prepare_native_sources.py
```

`prepare_native_sources.py` applies `sourceport/patches/melee-native.patch` against the pinned
upstream commit. Configuring `sourceport/game` runs it with `--check` and stops if unapplied.


Configure and build the game DLL (MinGW-w64 GCC 14+ with Ninja):

```powershell
cmake -S sourceport/game -B build-sourceport-gcc -G Ninja "-DCMAKE_TOOLCHAIN_FILE=../cmake/mingw-w64-x86_64.cmake" "-DMELEE_MINGW_ROOT=C:/toolchains/mingw64"
cmake --build build-sourceport-gcc --target melee_game --parallel
```

Configure and build the host (MSVC):

```powershell
cmake -S . -B build-review -G "Visual Studio 17 2022" -A x64
cmake --build build-review --config Release --target melee_source --parallel
Copy-Item build-sourceport-gcc/melee_game.dll build-review/port/Release/
Copy-Item build-sourceport-gcc/melee_game.snapexcl,build-sourceport-gcc/melee_game.syms build-review/port/Release/
build-review/port/Release/melee_source.exe --iso "C:/path/to/melee.iso" --threaded-renderer
```

Use matching `-DMELEE_CPU_BASELINE` values for DLL and host (`AVX2` default; `SSE2` for compatibility).
See [training-mods.md](training-mods.md) for Training Mode CE and 20XX CPUs.

## Probing a build and exit codes

- `melee_source.exe --help` lists all launch options and exit codes (`port/app/main.cpp`).
- `melee_source.exe --print-info` prints one JSON object before C runtime startup and exits 0 without a
  disc, window or log (`port/app/early_start.cpp`; tested by `port/tests/print_info_test.py`).
- `replay_speed: true` in `--print-info` advertises `--replay-speed <0.1..1>`. Pass a number such
  as `0.2` with `--replay` or `-i` to start playback at that multiple of normal speed. The default
  is `1`. Invalid values return exit code 2. Replay sound is muted below `1`.
- `replay_start: true` and `replay_end: true` advertise `--replay-start <frame>` and
  `--replay-end <frame>` with a complete replay. These are independent, inclusive integer
  Slippi frame numbers (the first is `-123`). Playback seeks unseen to start and exits 0
  after showing end. Invalid, reversed or unavailable ranges exit 2. The bounded viewer
  uses the launch speed and ignores interactive replay controls.
- `record_video: true` advertises recording on Windows with a usable Vulkan or D3D12 device. Use
  `--replay <file> --record-video <folder> --record-fps <positive integer>
  --record-schedule <file> [--record-size WxH]`, with `--backend vulkan` (the default) or
  `--backend d3d12`. Recording runs hidden, silent, and unpaced, with host overlays off.
  `--backend d3d11` exits 2. The output canvas defaults to 960x720.
  Each dimension may be 1–4096. The game image keeps its 4:3 aspect.
- The UTF-8 schedule contains one decimal Slippi time per line. Blank lines are ignored.
  Entries may repeat, use arbitrary spacing, and go backward. Integers select exact game
  images. For a fractional time, `replay_frame = ceil(time)` and
  `phase = 1 + time - replay_frame` interpolate from the previous tick to that frame.
  A hard cut uses the exact image at phase 1. Use a schedule in place of the playback bounds.
- Use a new or empty output folder. Lossless RGB PNG images are named `frame_000000.png`,
  `frame_000001.png`, and so on in schedule order. On success, exit 0 and `frames.json`
  give the dimensions, nominal FPS and actual sample for every image in the same order:
  `{"width":960,"height":720,"fps":60,"frames":[{"replay_frame":67,"phase":1}]}`.
  A failed write may leave partial images without `frames.json`. Replays refused by the
  game keep exit 5.
- `--no-dialogs` suppresses message boxes and exits with the documented status code; automated modes
  (`--hidden`, `--headless`, one-shot CLI commands) enable it automatically.
- Replay refusal (exit 5) is tested by `port/tests/replay_refusal_test.py`.

Launcher integrations should use the option table and exit codes from `--help`. Closing the replay
viewer before it finishes, including during a takeover, returns 4. Treat it as a clean cancellation
and stop the replay queue. Exit 5 means the match never started. On refusal the log names the
unsupported fighter, costume, stage or required content, and no recording is written. The early probe
can answer on an unsupported CPU and reports null plugin fields with `game_library_error` when it
cannot read the adjacent library. The one-shot tests pipe stdout and close stdin so a modal dialog
counts as a timeout, rather than leaving an unattended launcher blocked.

## Running the tests

```powershell
python tools/run_tests.py quick --build   # host + game quick tests (no game run, no disc)
$env:MU_GAME_TESTS="1"
python tools/run_tests.py game            # client/disc checks (match digest, p2p pair, ...)
python tools/run_tests.py slow            # long tests and on-demand port_slippi_* targets
```

Labels are in `port/tests/test_labels.cmake` and `sourceport/game/CMakeLists.txt` (`mu_game_tests`).
See `python tools/run_tests.py --help`. To re-record an intentional gameplay change's digest:
`python port/tests/match_digest_test.py <melee_source.exe> --record`.

Tests here run real code (a parser, validator, codec, model, or built program); do not add tests that
only grep source text.
