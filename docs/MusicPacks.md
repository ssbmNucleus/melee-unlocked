# Custom music and audio packs

1. Open the standalone Settings window, go to **Audio**, enable **Use custom music**, and click
   **Open music packs** (use the folder it opens; it belongs to the executable you are running).
2. Open `Tracks.txt` in that folder to see the menu and stage music names on your ISO (if missing,
   reopen the folder while the game is running with an ISO loaded).
3. For a listed track such as `/audio/name.hps`, put your replacement in `MusicPacks/audio/` as
   `name.mp3`, `name.wav`, `name.m4a`, `name.flac`, `name.ogg`, or `name.hps` (keep the extension
   matching the actual format; renaming an MP3 to `.hps` does not convert it).
4. Leave and re-enter the stage or menu to start the new track.

- **Random playlists:** put supported files with any names in `MusicPacks/audio/name/`. A direct file
  (`MusicPacks/audio/name.mp3`) takes priority over a playlist folder. The game chooses again on each start of that track.
- **Shared playlists:** join track names with `+`, e.g. `MusicPacks/audio/name+othername/`. A
  single-track folder takes priority over a shared one.
- Extract ZIP packs so the path is `MusicPacks/audio/...` with no extra wrapper folder. Music packs
  replace music only (not voices or SFX) and are local-only online.
- Troubleshooting: verify **Use custom music**, Volume/Music sliders, the exact name in `Tracks.txt`,
  and `jukebox:` lines in `melee_port.log`. Vanilla audio and unsupported/damaged files use the disc track.
  Windows uses Media Foundation decoders; HPS must be stereo; decoded audio is capped at 10 minutes.
