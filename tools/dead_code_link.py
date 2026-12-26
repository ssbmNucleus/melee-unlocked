#!/usr/bin/env python3
"""Build the two opt-in linker audits and map discarded functions to source."""

from collections import defaultdict
from functools import lru_cache
import json
from pathlib import Path
import re

from build_jobs import compiler_pool
from dead_code_common import GAME, HOST, REPORTS, ROOT, build_targets, configure, first_party_files, save_json
from dead_code_size import functions

GAME_BUILD = ROOT / "build-gcc-audit-link"
HOST_BUILD = ROOT / "build-host-audit-link"
GCC_DISCARD = re.compile(r"removing unused section ['`](\.text[.$]([\w]+))' in file ['`](.+?)'")
MSVC_DISCARD = re.compile(r"^ +Discarded (.+) from (\S+\.obj\)?)$", re.M)
MSVC_DECORATED = re.compile(r'^"(.+)" \((\?\S+)\)$')
MSVC_FUNCTION = re.compile(
    r"\b__(?:cdecl|stdcall|fastcall|vectorcall|thiscall) "
    r"((?:\w+::|`anonymous namespace'::)*\w+)\(.*\)(?:[ &\w]*)$"
)
MSVC_MAP_SYMBOL = re.compile(r"^\s+[\da-fA-F]{4}:[\da-fA-F]+\s+(\S+)\s+[\da-fA-F]+\s", re.M)


def source_objects(build):
    entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    objects = defaultdict(set)
    for row in entries:
        base = Path(row["directory"])
        obj = (base / row["output"]).resolve()
        src = (base / row["file"]).resolve()
        # MSVC uses archive:member or a bare object name. GNU ld gives a build-relative path.
        objects[obj.as_posix().casefold()].add(src)
        objects[obj.name.casefold()].add(src)
        target = next((part[:-4] for part in obj.parts if part.endswith(".dir")), "")
        if target:
            objects[f"{target}.lib({obj.name})".casefold()].add(src)
        if target == "melee_source":
            objects[f"melee_source:{obj.name}".casefold()].add(src)
    return objects


@lru_cache(maxsize=None)
def definitions(path):
    names = defaultdict(list)
    for row in functions(path):
        names[row["function"].rsplit("::", 1)[-1]].append(row)
    return names


def msvc_discards(log, link_map):
    retained = set(MSVC_MAP_SYMBOL.findall(link_map))
    for display, obj in MSVC_DISCARD.findall(log):
        matched = MSVC_DECORATED.match(display)
        if matched:
            function = MSVC_FUNCTION.search(matched[1])
            if not function:
                continue
            name = function[1].replace("`anonymous namespace'::", "")
            symbol = matched[2]
            if symbol.partition("@")[0] != "?" + name.rsplit("::", 1)[-1]:
                continue
        else:
            name = symbol = display
        if symbol in retained:
            continue
        if re.fullmatch(r"(?:\w+::)*[a-zA-Z_]\w*", name):
            yield name, obj if obj.endswith(")") else f"melee_source:{obj}", symbol


def report(build, discards, scope):
    objects = source_objects(build)
    rows, unmapped = {}, set()
    for name, obj, symbol in discards:
        obj = obj.strip('"')
        key = obj.replace("\\", "/").casefold()
        paths = objects.get(key)
        if paths is None and ":" not in obj:
            paths = objects.get((build / obj).resolve().as_posix().casefold())
        if not paths or len(paths) != 1 or (path := next(iter(paths))) not in scope:
            continue
        file = scope[path]
        choices = definitions(file).get(name.rsplit("::", 1)[-1], [])
        if "::" in name:
            choices = [row for row in choices if row["function"] == name]
        if len(choices) > 1:
            unmapped.add((file, symbol))
        if len(choices) != 1:
            continue
        row = choices[0]
        rows[file, row["start"]] = dict(row, symbol=symbol)
    return dict(
        functions=sorted(rows.values(), key=lambda row: (-row["nloc"], row["file"], row["start"])),
        unresolved=[dict(file=file, symbol=symbol) for file, symbol in sorted(unmapped)],
    )


def line_total(reports):
    lines = set()
    for result in reports:
        for row in result["functions"]:
            lines.update((row["file"], line) for line in range(row["start"], row["end"] + 1))
    return len(lines)


def main():
    scope = {ROOT / name: name for name in first_party_files()}
    configure(HOST_BUILD, HOST, "-DMU_HOST_LINK_AUDIT=ON")
    (HOST_BUILD / "link-audit.stamp").touch()
    host_log = HOST_BUILD / "link.log"
    build_targets(HOST_BUILD, "melee_source", log=host_log, verbose_link=True)
    host_trace = host_log.read_text(encoding="utf-8", errors="replace")
    if "Discarded" not in host_trace:
        raise SystemExit(f"Missing MSVC discard trace: {host_log}")
    host_map = (HOST_BUILD / "port/Release/melee_source.map").read_text(encoding="utf-8", errors="replace")
    host = report(HOST_BUILD, msvc_discards(host_trace, host_map), scope)

    configure(GAME_BUILD, GAME, "-DMU_GAME_LINK_AUDIT=ON")
    game_log = GAME_BUILD / "link.log"
    build_targets(GAME_BUILD, "melee_game", log=game_log.with_suffix(".latest.log"))
    latest = game_log.with_suffix(".latest.log")
    if "Linking " in latest.read_text(encoding="utf-8", errors="replace"):
        latest.replace(game_log)
    game_trace = game_log.read_text(encoding="utf-8", errors="replace")
    if "removing unused section" not in game_trace:
        raise SystemExit(f"Missing GNU ld discard trace: {game_log}")
    game = report(GAME_BUILD, ((name, obj, section) for section, name, obj in GCC_DISCARD.findall(game_trace)), scope)

    for item in (host, game):
        item["discarded_function_source_lines"] = line_total([item])
    save_json(REPORTS / "linker.json",
              dict(discarded_function_source_lines=line_total([host, game]), game=game, host=host))


if __name__ == "__main__":
    REPORTS.mkdir(parents=True, exist_ok=True)
    with compiler_pool(REPORTS / "linker.lock"):
        main()
