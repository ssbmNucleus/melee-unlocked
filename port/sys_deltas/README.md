# Slippi Sys deltas

Three VCDIFF patches reconstruct `GameSetup_gui.dat`, `slpCSS.dat`, and `SlippiCSS_gui.dat` (Slippi
3.7.0) from the player's own NTSC 1.02 disc (`port/runtime/host/sysgen.cpp`), avoiding shipping
Nintendo-derived whole files. Requires Python 3.9+ and `xdelta3` 3.2.1.

```sh
python3 port/sys_deltas/make_sys_deltas.py /path/to/GALE01r2.iso --targets-rev e6478b848
python3 port/sys_deltas/check_sys_deltas.py /path/to/GALE01r2.iso
python3 port/sys_deltas/make_sys_deltas.py /path/to/GALE01r2.iso --compliance-only
python3 -m unittest discover port/sys_deltas
```

- `--targets-rev` reads the three whole files from Git history instead of the working tree; inputs,
  source ordering, and encoding flags (`-e -f -S none -9 -a -A -n -D`) are deterministic.
- Both generator and checker require **zero hits** in the full-disc any-offset 64-byte compliance scan
  and an exact `target_sha1` match after decode.
- `manifest.json` (`format: vcdiff-xdelta3-3.2.1-nosecondary`) records `disc` (`id`, `revision`) and
  per-file ordered `sources` (concatenated in manifest order by `sysgen.cpp`), `target_sha1`/`size`,
  and `delta_sha1`/`size`. Any missing source or hash mismatch fails closed with no fallback.

To check reproducibility, generate twice with `--out <dir>` and byte-compare the deltas and
manifest. `check_sys_deltas.py --dir <dir>` checks each output against the disc. The scan
compares every nonuniform 64-byte delta window with aligned 32-byte positions in the entire ISO,
which covers any stored disc run of at least 96 bytes. Diagnostics include disc/file and delta
offsets. Apply in manifest order and check each source's size and SHA-1 before decoding; the
target SHA-1 is the integrity check because the encoder disables the VCDIFF window checksum.
