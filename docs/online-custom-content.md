# Custom fighters and stages online

Added fighters and stages use Direct and Teams. Ranked and Unranked use retail stages.

## The rule

A custom fighter (and, second, a custom stage) is selectable online only when **every player in the
session already has the byte-identical package installed**. Nothing is ever downloaded during match
setup and nothing is fetched from a peer or from SSBM Nucleus. Otherwise the fighter is shown greyed
out on the character select for the player who has it, with a plain line saying why, and A on it plays
the error sound. Also:

1. every machine is Nucleus and offers the capability bit for that kind of content;
2. the mode is Direct or Teams.

Anything else plays exactly as today.

## Capability (both halves)

The build message 0xE0 is append-only. After the product word and its version comes a fourth
capability byte `caps4` ("Nucleus content"), one byte shared with the items and Squad Strike jobs:

| bit | meaning |
| --- | --- |
| 0x01 | items rule (`MU_BUILD_CAPS4_ITEMS`, items job) |
| 0x02 | custom fighters (`MU_BUILD_CAPS4_CUSTOM_FIGHTERS`) |
| 0x04 | custom stages (`MU_BUILD_CAPS4_CUSTOM_STAGES`, Direct and Teams with setup hash support) |
| 0x08 | Squad Strike in Direct (`MU_BUILD_CAPS4_SQUAD`, squad job) |

A peer takes custom fighters only if its 0xE0 arrived, named the product `nucleus`, and set 0x02.
Detection, per remote: no 0xE0 within 3 s of the connection is Slippi Dolphin or a pre-0xE0 build; an
0xE0 without the product word is Melee Unlocked; one without `caps4` or the bit is an older Nucleus.
In all three cases every added fighter is greyed out ("P2's game cannot use added fighters.").
`MELEE_TEST_NO_CUSTOM_FIGHTERS=1` clears the bit and this machine's own offer, sends no list and
ignores lists, to play an older Nucleus in tests. `MELEE_TEST_ROSTER_GREY=<mask>` greys those roster
fighters on the offline select (tests only: agent copies cannot log in to reach Direct's select).

## Fighters

**Identity.** SHA-256 over `nucleus-fighter-3`, the roster record the game receives, then the name
and SHA-256 of every root file the roster serves, sorted by lowercase filename. The manifest can
use a results filename, movie extension or sound extension for gameplay data. Those names grant
no exception. The separate `sound/` folder feeds the synthesized sound bank and name call. Its
bank state affects sound routing and cleanup. Fighter animation timing comes from the action
table and animation archive. The local fighter ID follows folder order, independent of the
grid's install order.

**Offered online:** every installed fighter in the first 32 that brings no code of its own (a
`.mufighter` plugin waits for plugin trust) and serves no file name another installed fighter already
serves (the first owner of a name wins on each machine, so a clash could load different bytes on each
side). Whether it came from SSBM Nucleus does not matter: the content hash decides.

**Announce.** Message 0xEC `NP_MSG_MU_CONTENT`: `'M' 'U' 'C'`, version 1, kind 1 HAVE = sender port,
count (0..32), then per fighter {the sender's id for it (26..57, increasing), content SHA-256}: 7 + 33
bytes per fighter, at most 1,063 bytes total. Sent to each peer with the bit once its 0xE0 arrived, and again to all
of them whenever this machine's offered set changes (`NetplayClient::SendFighterListIfDue`, every
frame the online select polls). Decoded strictly (`hle/mu_content_wire.h`) and bound to the ENet
sender's negotiated port; a later list replaces an earlier one. Kind 2 is kept for stages.

**Verdict,** per fighter of this machine, every frame (`host::online_fighters`): before any peer is
connected, every offered fighter is selectable (a Direct or Teams search may start with one); once
connected, it is selectable only if every peer took the bit and every peer's list has its content
hash. While a build message (3 s) or a list (10 s) is on its way the verdict waits; after that a peer
without one counts as a game that cannot use added fighters. Each machine computes the verdict on its
own fighters; a fighter only one side has is greyed on that side, and the other side has no icon for
it at all (it has no such fighter). Both sides agree because the lists are symmetric.

**Map.** A remote 0x82 that locks in an id of 26 or more is mapped through that peer's list to the
content hash, then to this machine's fighter with that hash; the match block holds local ids. The
pick never goes out until every player has the fighter, so the mapping is always there by then (lists
go before the 0x82 on the same ordered channel); a lock-in that does not map is refused as a foreign
character, as before. Whether the pick may go out is judged on what arrived (every remote's build bit
and list, `online_fighters::every_peer_has`), not on the select screen's verdict: a pick locked
before connecting is sent the moment the connection is made, before the screen's next look.

**Setup hash.** `setup_inputs_hash` is unchanged: every side hashes the ids as sent. In
`setup_block_hash`, when a port's fighter is custom its id byte becomes 0xFE and its content hash is
folded in after `nucleus-fighters-1`, so sides with different local ids agree, and a disagreement on
which fighter it is can never start. With no custom pick the bytes hashed are exactly today's.
Before sending approval, each client rehashes the chosen fighters from fresh reads and keeps the
verified bytes for match loads. The same setup polls reuse that copy. A changed or unreadable
file at lock-in refuses the setup. The roster reader keeps digests of bytes it has already handed
the game, so agreement also checks any earlier preload that the game can still reuse.

**Refusal.** A pick made before connecting that turns out not to be on every machine is unlocked once
the verdict is known, with the line saying why, so the player picks again; its 0x82 went out as "no
character locked" all along. Pick previews of an added fighter go out as "no fighter".

**Replays.** Game Start records each client's local ID. The `nucleusFighters` metadata records
the package hash and name by port. Playback refuses a recording with a data-only fighter before
loading the match, identifies the fighter in the message and exits with code 5.

## Stages

In Direct and Teams, kind 2 of 0xEC carries the sender port and count (0–44), then the base's external stage id,
the SHA-256 of the installed DAT, and the length and bytes of its display name. The list is fixed for
the connection. The Custom page shows the lobby's installed stages and dims an icon when a player
lacks that file. Coded and solo-queue Teams both require all four players to have the file. Random draws
an added stage only when the picker opts in on the Random tile and the stage is available.

A custom selection uses the picker's list index plus `0xFF00` in the stage field. Every client resolves
it against that player's list, require the same base and digest on every peer, and validate and pin
the local DAT before approving the setup. The match block holds the retail base id, and the setup
hash also includes the DAT digest. The replay's `nucleusStage` metadata stores its SHA-256 and name.
Playback uses the recorded base id and digest to find the matching installed DAT, or names the
missing stage and exits with code 5 before starting the match.

## Stock Slippi and older Nucleus peers

Detected as above. Added fighters are then greyed out, and no new byte reaches such a peer: 0xEC goes
only to peers with the bit; the 0x82 of an added fighter never goes out (it is greyed, and a pick made
before connecting is sent masked, "no character locked", then unlocked); pick previews of an added
fighter go out as "no fighter". The only new byte on the wire toward any peer is `caps4` at the end of
0xE0, which older builds stop reading before.

## What the player sees

Melee's own online select screen and its own text lines, no overlay. Added fighters have their icons
on the bottom row's corners in Direct and Teams. One not every player has is dark grey; with the hand
over it the free status line says "P2 does not have Slippy installed." or "P2's game cannot use added
fighters." (Teams: the first player who lacks it); A plays the error sound. A pick unlocked after
connecting keeps that line until another fighter is locked in. Right after connecting, for a moment:
"Checking P2's fighters."

## Risks

- **Metadata-only differences.** Title, description or folder name changes do not matter (not hashed);
  a repackaged zip with identical files has the same content hash.
- **Sound banks and other presentation files.** Not hashed (see Identity): two players may hear
  different sounds for the same fighter. A presentation file that the simulation does read after all
  would be a desync risk; the list is short and named.
- **Clone determinism under rollback.** Proven by loopback runs with `--lag-ms` forcing rollbacks.
- **Hashing time.** The offered fighters are hashed on the first connected frame (about 50 ms per
  10 MB), cached by file size and time for the run.
- **Hostile peer.** A peer only names ids and hashes; nothing is downloaded, and a lock-in that does
  not map to a fighter this machine has is refused.
