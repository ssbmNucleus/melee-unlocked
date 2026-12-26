# GD Melee UI import boundary

**Status: settings toolkit port in progress; visual and interaction validation required.**

Reference repositories:

- Art and motion workspace: <https://github.com/GurekamDhillon/gd-melee-workspace>
- Runtime frontend: <https://github.com/GurekamDhillon/melee/tree/pc-port>

Reviewed revisions: workspace
`477aff14eb2608ccf7780f936e65136cb1c1cbe2`; runtime
`efc484806c4137cca67bbc9129a29e1d863a54d7`.

The workspace specifies menu motion in `menu/pipeline/hub_motion.py`. The
runtime specifies menu structure and behavior in `src/melee/gm/gmfrontend.c`
and its included frontend files. Both repositories state GPL-2.0-or-later
for their source.

Files in `assets/` are extracted `mergedimage.png` previews from these workspace
sources at the revision above: `menu/out/ora/frame_*.ora`, `panel_bg.ora`,
`row_ng.ora`, `row_sel.ora`, `glyph_a.ora`, `glyph_b.ora`, `cursor_hand.ora`,
`btn_play_*.ora`, and `btn_continue_*.ora`. These previews are packaged under
`ui_sources/gd_melee/`. The upstream workspace identifies them as placeholder art.

Keep every future GD Melee-derived menu file, image, font, layout, or animation
in this directory and record its original path and license before building it.
Do not copy game-derived Nintendo assets or screenshots here. Route calls
through a small adapter so deleting this directory and its build entry removes
this UI treatment without touching the other appearances.

## Current toolkit import (2026-09-24)

The reviewed workspace's `menu/out_kit` defines the reference Options
palette, chrome, list and widget geometry, and motion. The runtime reference
is `gmfrontend_kit.inc` and `gmfrontend_kitlist.inc`.

The eight Source Sans 3 font atlases are decoded losslessly from the reviewed
workspace's `_build/ui/font_*_latin_0.gxtex` using the runtime repository's
`pc/tools/png2gx.py`. Settings load the Source Sans 3 OTFs from
`menu/SourceSans3/`. Their SIL Open Font License is included at
`assets/kit/SourceSans3-OFL.md`.
