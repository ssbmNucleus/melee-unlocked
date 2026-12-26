# Replay validation

`tools/replay_compare.py` plays one `.slp` recording and compares every reference frame and
player/follower on eight Slippi post-frame fields (action state, position X/Y, facing, percent,
shield, stocks, internal character id), using exact float bits (including signed zero and NaN).
`tools/replay_batch.py` runs batches with SHA-256 cache reuse (`--no-cache` forces fresh runs) and
fails on short counts, timeouts, frame gaps, malformed payloads, or mismatches. Runs are hidden,
muted, and isolated; `REPLAY_COMPARE_EXTRA` passes extra client flags. See each script's `--help`
and `tools/test_replay_validation.py`.

```powershell
python tools/replay_batch.py --src <recordings-dir> --count 20 --out <out-dir> --iso <melee.iso> --exe <melee_source.exe>
```

Default batches exclude added external fighter IDs (`--include-mods` includes them). Exits: 0 pass,
1 state/coverage failure, 2 input/process error.

Use the required installed fighter packages when including exact-package plugin recordings.
An unclosed zero-length raw block is read through its last complete event; trim an incomplete
terminal frame. Truncation of a finalized payload and unknown events fail. Malformed input
cannot silently disappear from corpus selection. Extra output frames outside the reference
interval are reported separately.

Each run keeps its result JSON, stdout/stderr and game log. Batches also write
`summary.json` and `summary.txt`. Reuse requires matching inputs, tools, options, and
recorded output hashes. Failed/legacy results never become cached passes; a cache miss uses
a fresh folder so saved state cannot carry over.

## Explicit preframe baseline (`--allow-preframe-ulp`)

The default gate requires exact bits from frame -123 onward. `--allow-preframe-ulp` permits only six
measured 1-ULP float32 Y pairs during the entry animation (frames -118, -113, -108; defined in
`tools/replay_compare.py`). Any other field, larger delta, unknown pair, or in-play difference still
fails. Ignoring negative frames globally is not an accepted gate.

## Fighter core digest (`tools/fighter_digest.py`)

Compares declared scalar fields from `MELEE_DUMP_FIGHTERS` post-frame dumps against a schema binding
both `melee_game.dbg` and the generated field map by SHA-256 (exact float bits, no tolerance). See
`tools/fighter_digest.py --help`, `tools/fieldmap/fighter_core_v1.json`, and
`tools/test_fighter_digest.py`.

```powershell
python tools/fighter_digest.py <console.bin> <native.bin> --schema tools/fieldmap/fighter_core_v1.json --native-debug build-gcc/melee_game.dbg --field-map tools/fieldmap/fighter_map.json --expected-replay <reference.slp> --first 0 --last 120 --out <result.json>
```

The v1 schema checks 15 scalar fields (player index, motion id, facing, self velocity XYZ, position
XYZ, pressed/released buttons, animation frame, percent, shield health, ledge cooldown) and records
the exclusion reason for pointers, unions, bones, RNG, items, and stage state. `--extension-schema`
adds reviewed per-fighter scalar views.

Set `MELEE_DUMP_FIGHTERS=0:120` for the example interval. The core schema checks the exact
same frame/port/follower keys in both dumps and the replay, including frame zero. It validates
bone companion structure without comparing bone values. A pass cannot mark a fighter ready.
Use `tools/fieldmap/rebind_schema.py` to rebind verified offsets/types after rebuilding; the
old schema is tied to its debug and map hashes. The retail dump record is 9,196 bytes
(the debugger's 9,520-byte model includes expanded unions); native is 11,904 bytes.
