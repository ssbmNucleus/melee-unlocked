#!/bin/sh
# Nucleus Unlocked for Linux: starts the game with this folder's Sys files and persistent user data
# (tools/package_linux_release.py ships it at the top of the release folder).
#   ./Nucleus.sh                      the disc chosen last time, else melee.iso in this folder, else a
#                                     file picker (zenity or kdialog); the choice is remembered
#   ./Nucleus.sh /path/to/melee.iso   that disc (remembered too), then any other options
#   ./Nucleus.sh --settings           the settings window
#   ./Nucleus.sh --other-options      melee_source's own options (--help lists them)
# SPDX-License-Identifier: GPL-2.0-or-later
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P) || exit 1
cd "$here" || exit 1

# A message the player sees: on the terminal, and in a window when there is no terminal (started from
# a file manager or a desktop launcher).
say() {
  printf '%s\n' "$1" >&2
  if [ ! -t 2 ] && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    if command -v zenity >/dev/null 2>&1; then
      zenity --info --no-markup --title="Nucleus Unlocked" --text="$1" >/dev/null 2>&1
    elif command -v kdialog >/dev/null 2>&1; then
      kdialog --title "Nucleus Unlocked" --msgbox "$1" >/dev/null 2>&1
    fi
  fi
}

# Melee NTSC 1.02: game ID GALE01 at the start of the disc, disc revision 2 at byte 7.
is_melee() {
  [ -f "$1" ] && [ -r "$1" ] || return 1
  [ "$(head -c 6 -- "$1" 2>/dev/null)" = GALE01 ] || return 1
  [ "$(od -An -tu1 -j7 -N1 -- "$1" 2>/dev/null | tr -d ' \n')" = 2 ]
}

# The file the player picks, or nothing (cancelled, or no picker on this desktop).
pick() {
  if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    return 0
  elif command -v zenity >/dev/null 2>&1; then
    zenity --file-selection --title="$1" --file-filter="Melee disc (ISO, GCM) | *.iso *.ISO *.gcm *.GCM" \
      --file-filter="All files | *" 2>/dev/null
  elif command -v kdialog >/dev/null 2>&1; then
    kdialog --title "$1" --getopenfilename "$HOME" "*.iso *.ISO *.gcm *.GCM|Melee disc (ISO, GCM)" 2>/dev/null
  fi
}

remember() {
  mkdir -p "$(dirname -- "$remembered")" 2>/dev/null && printf '%s\n' "$1" > "$remembered.$$" 2>/dev/null &&
    mv -f "$remembered.$$" "$remembered" 2>/dev/null
  rm -f "$remembered.$$" 2>/dev/null
  return 0
}

# The game and its library are built for AVX2; a processor without it would stop on the first
# instruction with no message. The compatibility build, when this folder has one, runs instead.
game="$here/melee_source"
if ! grep -qw avx2 /proc/cpuinfo 2>/dev/null; then
  if [ -x "$here/melee_source_compat" ]; then
    game="$here/melee_source_compat"
  else
    say "Nucleus Unlocked needs a processor with AVX2 (Intel Core 4th generation, 2013, or newer; any AMD Ryzen). This processor does not have it."
    exit 3
  fi
fi

# The managed launcher supplies its own paths. Keep the original defaults for any other paths it
# relies on and leave the standalone profile alone.
managed=false
replay_override=false
for arg do
  case "$arg" in
    --user-dir|--settings-path) managed=true ;;
    --replay-dir) replay_override=true ;;
  esac
done
case "${1:-}" in
  --help|-h|--version|--print-info) exec "$game" "$@" ;;
esac

data=$here
if ! "$managed"; then
  case "${XDG_DATA_HOME:-}" in
    /*) data="$XDG_DATA_HOME/Nucleus Client" ;;
    *) data="$HOME/.local/share/Nucleus Client" ;;
  esac
fi

# A path as the system resolves it: every link followed, // and .. settled, the missing part kept.
canonical() { realpath -m -- "$1" 2>/dev/null; }
# Whether folder $1 is folder $2 or inside it (both canonical).
inside() { [ "$1" = "$2" ] || [ "$2" = / ] || case "$1" in "$2"/*) true ;; *) false ;; esac; }

# An automated run never starts on a real player's data. It is one by the game's own test
# (port/runtime/host/test_env.h): MELEE_AGENT_COPY=1, YOUGAME_AGENT_COPY=1 or any YOUGAME_TEST_LABEL. Its
# standalone start is refused, before anything is created or written, when the data folder it is about
# to use, resolved, is this account's own ~/.local/share/Nucleus Client (the password database's home,
# whatever $HOME says), is inside it or holds it; also when HOME is that home, or XDG_DATA_HOME is that
# home or its .local/share. Every later write uses the resolved folder, so what was checked is what is
# written. HOME and XDG_DATA_HOME pointed at a test folder (even one inside the real home) start as usual.
if { [ "${MELEE_AGENT_COPY:-}" = 1 ] || [ "${YOUGAME_AGENT_COPY:-}" = 1 ] || [ -n "${YOUGAME_TEST_LABEL:-}" ]; } &&
   ! "$managed"; then
  refused=""
  account_home=$(getent passwd "$(id -u)" 2>/dev/null | cut -d : -f 6)
  if [ -z "$account_home" ]; then
    refused="this account's home is not in the password database (getent passwd)"
  elif ! account_home=$(canonical "$account_home") || ! own=$(canonical "$account_home/.local/share/Nucleus Client") ||
       ! checked=$(canonical "$data"); then
    refused="the data folder $data cannot be resolved (realpath -m, from GNU coreutils)"
  elif inside "$checked" "$own" || inside "$own" "$checked"; then
    refused="the data folder $data is the account's own ($own)"
  elif [ -n "${HOME:-}" ] && [ "$(canonical "$HOME")" = "$account_home" ]; then
    refused="HOME is the account's own home ($HOME)"
  else
    case "${XDG_DATA_HOME:-}" in
      /*) case "$(canonical "$XDG_DATA_HOME")" in
            "$account_home"|"$account_home/.local/share") refused="XDG_DATA_HOME is the account's own ($XDG_DATA_HOME)" ;;
          esac ;;
    esac
  fi
  if [ -n "$refused" ]; then
    printf '%s\n' "agent: an automated run refuses a standalone start on the player's own data: $refused. Pass --user-dir and --settings-path, or point HOME and XDG_DATA_HOME at a test folder." >&2
    exit 2
  fi
  data=$checked
fi

# Locks: descriptor 8 on this folder and, for a standalone start, 9 on the data folder. The game takes
# both shared as it starts and holds them for as long as it runs (port/app/main.cpp, MELEE_FOLDER_LOCK_FD);
# the programs it starts do not get them. Moving old data (below) needs both alone, so a move never runs
# beside a game from this folder, or beside a game of another copy that keeps its data in the same folder.
# A game started without descriptor 9 (the desktop app's launches) locks the folder of its settings file
# itself.
locks=""
if [ -r "$here" ]; then
  exec 8<"$here" && locks=8
fi

if ! "$managed"; then
  if ! mkdir -p -- "$data"; then
    say "Nucleus Unlocked could not create its data folder: $data"
    exit 1
  fi
  if [ -r "$data" ]; then
    exec 9<"$data" && locks="${locks:+$locks,}9"
  fi
  if [ "$here" != "$(CDPATH= cd -- "$data" && pwd -P)" ]; then
    # What an earlier release kept beside this file (settings, User, Replays, codes, controller profiles,
    # mods) moves to the data folder once for each extraction: the marker names this folder by device,
    # inode and path. The game program does the move (port/linux/full/standalone_migration.cpp), logs it in
    # migration.log and prints what to do when it cannot. With nothing to move it only writes the marker.
    marker="$data/.migrated-$(stat -Lc '%d-%i' -- "$here" 2>/dev/null || echo 0)-$(printf '%s' "$here" | cksum | cut -d ' ' -f 1)"
    if [ ! -e "$marker" ]; then
      reason=$("$game" --move-standalone-data "$here" "$data" "$marker")
      case $? in
        0) ;;
        2) printf '%s\n' "Some old files are in use by another program; they move on a later start ($data/migration.log)." >&2 ;;
        3) say "Nucleus Unlocked is already running from this folder. Close it, then start again: your saves, replays and settings move to $data first."
           exit 1 ;;
        4) say "Nucleus Unlocked now keeps its saves, replays and settings in $data. Some old files were not moved because files with the same names were already there; they are still in $here (the list is in $data/migration.log)." ;;
        5) say "Another copy of Nucleus Unlocked is running, and it keeps its data in $data too. Close it, then start this one again: the saves, replays and settings in $here move to $data first."
           exit 1 ;;
        *) say "Nucleus Unlocked could not move its old data to $data. ${reason:-The reason is in $data/migration.log.} Nothing was lost: what did not move is still in $here (the details are in $data/migration.log)."
           exit 1 ;;
      esac
    else
      # A move cut short left its staging folder behind: the game program removes it.
      for staging in "$data"/.migration.*; do
        if [ -d "$staging" ]; then "$game" --move-standalone-data "$here" "$data" "$marker" >/dev/null 2>&1; break; fi
      done
    fi
  fi
fi
remembered="$data/User/disc-path"

run() {
  if ! "$managed" && ! "$replay_override"; then
    export MELEE_STANDALONE_DATA="$data"
  else
    unset MELEE_STANDALONE_DATA
  fi
  if [ -n "$locks" ]; then export MELEE_FOLDER_LOCK_FD="$locks"; else unset MELEE_FOLDER_LOCK_FD; fi
  exec "$game" --settings-path "$data/port-settings.ini" --sys-dir "$here/Sys" --user-dir "$data/User/Slippi" \
    --replay-dir "$data/Replays" --card-dir "$data/User/GC/CardA" "$@"
}

case "${1:-}" in
  --settings) shift; run --settings-window "$@" ;;
  -*) run "$@" ;;
  "") ;;
  *)
    disc=$1; shift
    if ! is_melee "$disc"; then
      say "$disc is not a Melee NTSC 1.02 disc image. Nucleus Unlocked needs your own Melee NTSC 1.02 ISO (GALE01, revision 2)."
      exit 2
    fi
    if ! "$managed"; then remember "$disc"; fi
    run --iso "$disc" "$@" ;;
esac

# No disc named: the one chosen last time, melee.iso beside this file, else ask.
disc=""
if [ -f "$remembered" ]; then
  disc=$(head -n 1 -- "$remembered")
fi
if ! is_melee "$disc"; then
  disc="$here/melee.iso"
fi
title="Choose your Melee NTSC 1.02 disc image (ISO)"
while ! is_melee "$disc"; do
  if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] || { ! command -v zenity >/dev/null 2>&1 && ! command -v kdialog >/dev/null 2>&1; }; then
    say "Nucleus Unlocked needs your own Melee NTSC 1.02 disc image. Start it with the disc's path: ./Nucleus.sh /path/to/melee.iso (or put the disc in this folder as melee.iso)."
    exit 2
  fi
  disc=$(pick "$title")
  if [ -z "$disc" ]; then
    say "Nucleus Unlocked needs your own Melee NTSC 1.02 disc image to start. Start it again and choose the file, or start it with: ./Nucleus.sh /path/to/melee.iso"
    exit 2
  fi
  title="That file is not Melee NTSC 1.02. Choose your Melee NTSC 1.02 ISO"
done
remember "$disc"
run --iso "$disc"
