# Training mods

## 20XX CPUs

**Settings > Game > 20XX CPUs** enables the native AI in offline matches. The VS CPU name plate
also offers per-player AI styles. Replays made by this client use the CPU options and styles
recorded for the match.

## Training Mode Community Edition

TM-CE is part of the game: its code is compiled in and its data files (`TM\eventMenu.dat`,
`lab.dat`, `labCSS.dat`, `wavedash.dat`) are built from the same pinned upstream commit and ship
beside the game. The 1-P menu's Event Match row reads **Training Mode** and opens TM-CE's event
menu; the retail events are not reachable while it is on. It is off in a Vanilla run, in online
play, in replay playback, in VS and the game's own Training Mode. TM-CE keeps its scores for the
session only. The memory card keeps the retail Event Match records and unlocks.

On TM-CE's Event Select screen, press L for global on-screen display toggles. X/Y changes their
position. B or Start saves and returns to Event Select. The Training Lab also has d2 Display Options
presets and a separate Controls menu.

## Audio controls

Disc file-cache warming and shader preparation finish before simulation and audio start. A live
graphics-mode or resolution change can still require new resources.

**Settings > Audio** offers Auto (Windows shared), Low latency (Windows shared), WASAPI exclusive,
and optional ASIO for audio interfaces. Auto adjusts buffering and remembers it per device.
Low latency fixes the software buffer at your selection; its name does not guarantee the fastest
end-to-end result. Both request the minimum shared period supported by the selected driver.
Exclusive takes over the selected Windows output. ASIO uses its selected driver and outputs 1
and 2, with a driver-default or explicit sample buffer; if it cannot start, Auto is used.

The slider controls the software queue. The device queue and processing period are reported
separately; their sum is not a measurement of speaker, HDMI or Bluetooth latency. Lower the
buffer while watching the gap counter, and raise it if gameplay develops gaps. Changing mode
requires a restart to negotiate a different device period. Buffer changes apply immediately.

The native game still supplies 32 kHz stereo AI samples. Output clock correction resamples them;
underruns fade towards silence and crossfade on recovery to avoid a hard discontinuity. This
does not make playback bit-exact to a GameCube. Digital loopback comparisons measure key press
to captured output on the tested PC; they exclude headphone and speaker delay and do not establish
a physical GameCube comparison or a universal fastest mode. Windows supports driver-dependent minimum shared-mode periods:
[Microsoft low-latency audio](https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/low-latency-audio).
