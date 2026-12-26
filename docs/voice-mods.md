# Voice mods per skin

A cosmetic zip can include the costume, pictures, and a fighter sound bank. Unlocked plays the attached bank for that costume, including when several ports choose the same fighter.

## How the game keeps fighter sounds

- `audio/us/<bank>.ssm` (English) and `audio/<bank>.ssm` (Japanese) hold the samples of one
  fighter: `fox.ssm`, `falco.ssm`, `captain.ssm`, `mars.ssm` (Marth), `emblem.ssm` (Roy), `zs.ssm`
  (Zelda and Sheik), `ice.ssm` (both Ice Climbers), and so on. 25 fighter banks.
- `smash2.sem` is the table of sound effects. Each one plays a sound of a bank by number. A voice
  mod never replaces it.
- A bank file is: four big-endian words (size of the sound table, size of the sample data, number
  of sounds, id of the first sound), the sound table (per sound: channel count, sample rate, then
  0x40 bytes per channel with the ADPCM addresses and coefficients), padding to 32 bytes, the
  ADPCM samples. The English and Japanese banks of one fighter differ (Fox: 50 sounds from id 516,
  or 54 from id 519).
- The game reads a bank in three reads (0x20 bytes, the sound table, the samples) and keeps it in
  audio memory across matches. It budgets each of its own banks' samples from a fixed table
  (`fox.ssm`: 573,216 bytes). A skin's bank does not use that room: it loads into a voice slot of
  its own (see Match playback), so it may be larger than the game's bank.

## What a mod zip may contain

| File | Meaning |
|---|---|
| one or more costume files (`.dat`, `.usd`) | the skin, one per costume slot; the file itself says which slot |
| `*.png` | portrait (`csp`, `portrait` in the name) and stock icon (`stock` in the name) |
| one `*.ssm` | the fighter's replacement sound bank; any file name |
| `mod.json` (optional) | `{"name": "Wolf", "slot": "Fox Green", "voice": "sounds/wolf.ssm"}` |

- `name` is the skin's display name. `slot` (a costume by fighter and color, or by file code
  `PlFxGr`) is only needed when the zip has no costume file. `voice` picks one bank when the zip
  holds several. With a costume file in the zip, the costume file decides the slot.
- A zip with several costumes of one fighter and one bank gives every one of them the bank.
- A bank alone (`.ssm`, or a zip with only a bank) is attached to an installed skin: the costume
  named by `mod.json` or by the file name (`Fox Green.ssm`), else the only selected skin of that
  fighter, else the only installed one. With no skin to attach to, it is refused with advice.
- The bank is recognised by its own header (sound count and first id), not by its name.

## Validation (import, and again at every launch against the disc)

A bank is refused, with the reason, unless all of these hold:

1. The header is consistent: the sound table ends where the header says, the file has sample
   data, every sound has 1 or 2 channels at 4 to 48 kHz, and every channel is ADPCM.
2. It has the same number of sounds and the same first sound id as the game's bank (English or
   Japanese), so every sound number keeps meaning the same thing.
3. Every sound has the same channel count as the game's sound, so each one can stand in for it.
4. Its sample data is at most 640 KiB (655,360 bytes), the size of a voice slot. The room the game
   keeps for its own bank (`captain.ssm`: 443,328 bytes) is not a limit.
5. The bank belongs to the skin's fighter.

Two things a console also plays are accepted instead of refused:

- A file that ends before the sample size its header names. Some tools round that size up to a
  32 byte block and do not write the padding, so the file is a few bytes short. The missing end is
  filled with silence when the bank is loaded.
- A sound whose start, loop or end address lies outside the sample data (or inside a part of the
  file that is missing). The bank is accepted, the import message says how many such sounds it has,
  and each of them plays the game's own sound. The game makes this check itself when it loads the
  bank, for installed and opponent packs alike, so no address outside the bank's slot ever reaches
  the mixer. A bank in which no sound lies inside the sample data is refused.

At launch the port checks the bank against each of the disc's language files. The game uses
the currently selected audio language. A pack that fits only English plays the disc's own voice
in Japanese.

## Match playback

The catalog's `voice` record points to `CosmeticMods/assets/<skin id>/companions/voice.ssm`.
The game asks for that companion when it creates the fighter. The same per-port costume lookup
handles local picks, a ready opponent skin, transformations, and the results models. A paired
costume can use either companion's voice when it has no bank of its own. Kirby's own requests use
Kirby's costume pack, and requests for the copied fighter's bank use that fighter's stock samples.

The retail bank mask, sound scripts, sound IDs, and announcer name calls stay in the stock path.
AX selects the costume's ADPCM description when both the request's bank and sample match the
costume bank. Each channel must match the stock loop flag: a replacement loops only where the
game's sound loops, because a looping sample on a one-shot sound would play until the scene ends.
A sound that fails uses its stock sample. The same rule applies to installed and opponent packs.
A replacement's length is not limited (the bank's 640 KiB is the only bound: about 36 seconds of
mono sound at 32 kHz). A long line holds one of the mixer's 64 voices (two for a stereo sound)
until it ends, the game stops it, or the scene ends; the cost of many long lines is that quieter
sounds are dropped sooner, as when the game itself runs out of voices. Shared effects
keep their original samples. The game reserves eight slots of 640 KiB in AX-only backing beyond
game-visible ARAM. A scene reuses a slot for identical bank bytes. A missing, malformed, or
over-limit pack uses stock samples.

## A skin from the website

A skin installed from the Mods menu carries its voice when the site's export of its card holds one.

- The export (`/api/posts/<mod>/export-nucleus/<file>`, a zip of at most 16 MiB and 16 files) may
  hold, beside the costume file and PNG pictures, one sound bank: a file ending `.ssm`, any name,
  byte for byte the file its author uploaded. Its file is at most 656 KiB (a voice slot of samples
  and 16 KiB of tables).
- The bank is checked exactly as a local import's (Validation above) and attached to the card's own
  costume. A bank that fails does not refuse the skin: the skin is installed without a voice and the
  result line says why (`Installed. No voice: another fighter's bank.`). Two `.ssm` files, or any
  file that is no costume, picture or bank, refuse the whole export.
- The card's own download (`download_url`) is the costume file alone. A file entry of the public
  listing may say `"voice": {"sha256": "...", "size": N}`: the Mods menu then installs that card
  through the export instead (and through its own download when the export gives nothing). The
  field only chooses the route; the bytes in the export decide what is attached.
- The wearer announces the bank's SHA-256 with the skin. An opponent's client that is told a voice
  hash asks for the export first (as a view, which counts no download) and uses the `.ssm` in it
  whose bytes have that hash, when the export also holds the costume file of the announced hash and
  the bank passes the same checks for that fighter. Otherwise it falls back to the card's own download
  for the skin alone, with the game's own voice. A skin already kept without that bank asks the
  export for it once.
- An export that was read and has no bank of that hash (or that the site does not offer) is
  remembered under the hash (`<hash>.novoice` in the opponent skin cache) and not asked again. An
  export that could not be asked (no answer, a server error) is asked again at the next match.

Online, the existing skin message can include the exact SHA-256 of the attached SSM. A receiving
client uses the pack when opponent skins are enabled and the verified costume export contains
an SSM with that hash. Local-only packs and unavailable downloads sound stock to the opponent.
When a verified costume is cached, the game uses its model immediately. A missing SSM is recorded
by its hash and uses stock voices until the listener receives a verified copy of that SSM.
The hash and samples are absent from match setup, checksums, and replays. Replay playback uses
stock voices.

## Mods tab and command line

- A skin with a bank is listed as `name (voice)`, with a `Voice: fox.ssm` line and a
  `Remove voice` button under its details.
- `--import-cosmetic <zip or .ssm>` imports, `--cosmetic-status` prints `| voice fox.ssm` on the
  skin's line.

Tests: `port_cosmetic_mods` (the bank rules, local imports), `port_skin_voice` (a site export's bank at
install, an opponent's fetch of it), `port_mod_browser_voice` (the Mods menu's route for a card with a
listed voice), `native_synth_bank` (the game's loader and the loop rule).
