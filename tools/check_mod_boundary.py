#!/usr/bin/env python3
"""Check the engine's dependencies on optional mods."""
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from collections import defaultdict
from functools import cache
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
HOST = ("port/app/", "port/runtime/", "port/mods/")
GAME = ("sourceport/game/shim/", "sourceport/game/include/",
        "sourceport/game/mods/", "sourceport/extern/melee/")
MOD_DIRS = ("port/mods/", "sourceport/game/mods/")
ABI = "port/runtime/abi/mu_content_service.h"
TEXTURE_ABI = "port/runtime/abi/mu_texture_source.h"
STAGE_SELECT_ABI = "port/runtime/abi/mu_stage_select_wire.gen.h"
TEXTURE_PROVIDER = "port/mods/texture_packs.cpp"
TEXTURE_PROVIDER_FILES = {TEXTURE_PROVIDER, "port/mods/texture_packs.h"}
WIRING = "port/app/mod_content_wiring.cpp"
SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp", ".inl", ".inc", ".s", ".asm", ".m", ".mm"}
MENU_FILES = {"menu_archives.cpp", "menu_archives.h", "menu_archive_browser.cpp",
              "menu_archive_provider.cpp", "menu_archive_release.inc", "menu_parts.cpp", "menu_parts.h",
              "mu_mods_category_menus.c"}
STAGE_SOURCES = {
    "host": {"port/mods/new_stages.cpp", "port/mods/new_stage_provider.cpp", "port/mods/new_stage_browser.cpp"},
    "game": {"sourceport/game/mods/mu_new_stages.c", "sourceport/game/mods/mu_mods_category_new_stages.c"},
}
STAGE_SKIN_SOURCES = {
    "host": {"port/mods/stage_skin_provider.cpp", "port/runtime/host/cosmetic_stage_pools.cpp"},
    "game": {"sourceport/game/shim/mu_mods_category_stages.c", "sourceport/game/mods/mu_stage_skin_compat.c"},
}
MUSIC_SOURCES = {"host": {"port/mods/music_packs.cpp"}, "game": set()}
STAGE_REGISTRATION = {
    "port/runtime/host/mods_menu_categories.cpp": {"optional_stage_category"},
    "sourceport/game/shim/mu_mods_categories.c": {"mu_mods_category_new_stages"},
    "sourceport/game/shim/mu_stage_select_extension.c": {"mu_stage_select_extension_optional"},
}
STAGE_SUPPORT = {
    "port/runtime/host/mod_data_safety.h", "port/runtime/host/stage_dat_safety.h",
    "sourceport/game/include/mu_stage_select_extension.h", "sourceport/game/include/mu_match_content.h",
    "sourceport/game/include/mu_disc.h",
}
SHARED_RELEASE_ROW = ("port/mods/release_scope.cpp", "port/mods/menu_archive_release.inc")
MENU_SUPPORT = {"port/runtime/host/http_client.h", "port/runtime/abi/mu_menu_parts_wire.h",
                "port/third_party/nlohmann/json.hpp"}
# Standalone GX textures, HSD archives, and the bounded HSD model reader.
MENU_PART_CODECS = {"port/runtime/gx/gx_texture.h", "port/runtime/hle/slippi_hsd_links.h",
                    "port/runtime/host/model_check.h"}
# The existing category tables belong to the Gallery. Their optional slot is
# generic and is separate from the provider binding used by engine startup.
GALLERY_SLOT = {
    "port/runtime/host/mods_menu_adapter.h": "extra_category",
    "port/runtime/host/mods_menu_categories.cpp": "extra_category",
    "port/runtime/host/mods_menu_install.cpp": "extra_category",
    "sourceport/game/shim/mu_mods_categories.c": "mu_mods_category_extra",
}
MENU_NAMES = {"menu_mods", "MenuMods", "modsmenus", "mu_mods_category_extra", "extra_category"}
MENU_WORDS = re.compile(r"\b(?:" + "|".join(sorted(MENU_NAMES)) + r")\b")
PROVIDER_NAMES = {"mu_content_bind", "mu_content_bind_stage_presentation", "mu_content_services"}
PROVIDER_SERVICE = "port/app/source_host_content.cpp"

# Legacy interfaces still declared in engine directories. Capture the actual
# identifier (including the namespace member), not just its mod type.
LEGACY_NAMES = {
    "Mods and Gallery": r"\b(?:mu_mods_\w+|MuMods\w*|MU_MODS_\w+|"
                        r"(?:mods_menu|mod_browser|release_scope)::\w+|"
                        r"mod_browser_command|republish_from_mods_menu)\b",
    "Doubles lobby": r"\b(?:mu_lobby_(?:list|menu)_\w+|lobby_directory::\w+)\b",
    "Skins and profiles": r"\b(?:skins::\w+|cosmetics::\w+|mu_(?:opponent_skin|skin_slot)\w*)\b",
    "Stage skins": r"\b(?:mu_stage_skin\w*|(?:served|resolve|index|read)_stage_skin\w*)\b",
    "New Stages": r"\b(?:mu_new_stages_\w+|(?:new_stages|dat_archive)::\w+|"
                  r"(?:load_(?:online|replay)|read|plan|recorded)_new_stage|new_stages_command|"
                  r"MU_CMD_NEW_STAGES|g_new_stage_(?:entry|path|slots)|mu_mods_category_new_stages|"
                  r"optional_stage_category|mu_stage_select_extension_optional)\b",
    "Effects": r"\b(?:effect_slots::\w+|player_fx_test::\w+|mu_player_fx_\w+)\b",
    "Fighters and sound": r"\b(?:(?:fighter_package|online_fighters|fighter_sound|roster)::\w+|"
                          r"mu_mex_\w+|(?:installed_fighters|plugin_source)_folder|publish_roster)\b",
    "Music packs": r"\b(?:music_packs::\w+|\w*music_pack\w*|index_music_paths)\b",
    "Texture packs": r"\b(?:\w*texture_pack\w*|\w*texpack\w*)\b",
    "Gecko and built-in rules": r"\b(?:(?:gecko|gecko_fn|gecko_session|gecko_online|user_gecko)::\w+|"
                                r"mu_gecko_\w+)\b",
    "Training and TM-CE": r"\b(?:mu_tmce_\w+|mu_training_\w+)\b",
}
LEGACY_NAMES = {kind: re.compile(pattern) for kind, pattern in LEGACY_NAMES.items()}
# Cheap literal rejection before applying the corresponding whole-file regex.
# Every alternative in a classifier must contain at least one of its markers.
LEGACY_MARKERS = {
    "Mods and Gallery": ("mu_mods_", "MuMods", "MU_MODS_", "mods_menu", "mod_browser",
                         "release_scope::", "republish_from_mods_menu"),
    "Doubles lobby": ("mu_lobby_", "lobby_directory::"),
    "Skins and profiles": ("skins::", "cosmetics::", "mu_opponent_skin", "mu_skin_slot"),
    "Stage skins": ("mu_stage_skin", "_stage_skin"),
    "New Stages": ("mu_new_stages_", "new_stages", "dat_archive::", "_new_stage",
                   "MU_CMD_NEW_STAGES", "optional_stage_category", "mu_stage_select_extension_optional"),
    "Effects": ("effect_slots::", "player_fx_test::", "mu_player_fx_"),
    "Fighters and sound": ("fighter_package::", "online_fighters::", "fighter_sound::", "roster::",
                           "mu_mex_", "_folder", "publish_roster"),
    "Music packs": ("jukebox::", "music_pack", "index_music_paths", "music_play_command"),
    "Texture packs": ("texture_pack", "texpack"),
    "Gecko and built-in rules": ("gecko::", "gecko_fn::", "gecko_session::", "gecko_online::",
                                "user_gecko::", "mu_gecko_"),
    "Training and TM-CE": ("mu_tmce_", "mu_training_"),
}
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
COMMENTS_OR_STRINGS = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.S)


@cache
def relative(root, path):
    try:
        return Path(os.path.abspath(path)).relative_to(root).as_posix()
    except ValueError:
        return None


def sources(root, prefixes):
    for prefix in prefixes:
        for path in (root / prefix).rglob("*"):
            if path.suffix.lower() in SUFFIXES and path.is_file() and ".git" not in path.parts:
                yield path


def optional_mod(path, owners):
    return path.startswith(MOD_DIRS) and path not in owners


def source_edges(root, side, owners, source_text=None):
    prefixes = HOST if side == "host" else GAME
    indexed = defaultdict(set)
    for path in owners:
        indexed[Path(path).name].add(path)
    for path in sources(root, MOD_DIRS):
        indexed[path.name].add(relative(root, path))
    private = defaultdict(set)
    checked_dirs = ("port/app/", "port/runtime/") if side == "host" else GAME[:2]
    for path in sources(root, checked_dirs):
        if path.suffix.lower() in {".h", ".hpp", ".inc", ".inl"}:
            private[path.name].add(relative(root, path))

    @cache
    def include_exists(candidate):
        return candidate.is_file()

    files = sources(root, prefixes) if source_text is None else (root / name for name in source_text)
    for path in files:
        name = relative(root, path)
        if name == WIRING:
            continue
        own = owners.get(name)
        mod = optional_mod(name, owners)
        code = path.read_text(encoding="utf-8", errors="replace") if source_text is None else source_text[name]
        code = code.replace("\\\n", "")
        code = COMMENTS_OR_STRINGS.sub(lambda m: m[0] if m[0][0] in "\"'" else "\n" * m[0].count("\n") + " ", code)
        for header in INCLUDE.findall(code):
            header = header.replace("\\", "/")
            resolved = []
            for base in (path.parent, root, root / "sourceport/game/include", root / "port"):
                candidate = base / header
                if include_exists(candidate):
                    resolved = [relative(root, candidate)]
                    break
            if not resolved:
                resolved = [p for p in indexed[Path(header).name]
                            if p.endswith("/" + header) or "/" not in header]
            if not resolved and mod:
                resolved = [p for p in private[Path(header).name]
                            if p.endswith("/" + header) or "/" not in header]
            if len(resolved) > 1:
                yield name, "Forbidden", f"ambiguous ownership of {header}"
            for dependency in filter(None, resolved):
                target = owners.get(dependency)
                if dependency.startswith(MOD_DIRS) and not target:
                    target = "Menu packs" if Path(dependency).name in MENU_FILES else "Optional mods"
                if target in ("Menu packs", "Optional mods") and not mod:
                    kind = "Mods and Gallery" if (name, dependency) == SHARED_RELEASE_ROW else "Forbidden"
                    yield name, kind, f"include {dependency}"
                elif target and own != target and not mod:
                    yield name, target, f"include {dependency}"
                elif mod and dependency.startswith(HOST + GAME) and not target and dependency != ABI:
                    texture_service = name in TEXTURE_PROVIDER_FILES and dependency == TEXTURE_ABI
                    stage_select = name in STAGE_SOURCES[side] and dependency == STAGE_SELECT_ABI
                    part_codec = name == "port/mods/menu_parts.cpp" and dependency in MENU_PART_CODECS
                    if dependency not in MENU_SUPPORT | STAGE_SUPPORT and not (texture_service or stage_select or part_codec):
                        yield name, "Forbidden", f"include private engine header {dependency}"
            if not resolved and ("/mods/" in "/" + header or Path(header).name in MENU_FILES):
                yield name, "Forbidden", f"unresolved mod include {header}"

        # The category name and settings key also matter when used as strings.
        if not mod:
            for word in set(MENU_WORDS.findall(code)):
                kind = "Mods and Gallery" if GALLERY_SLOT.get(name) == word else "Forbidden"
                yield name, kind, f"reference {word}"
        code = COMMENTS_OR_STRINGS.sub(" ", code)
        for word in PROVIDER_NAMES.intersection(re.findall(r"\bmu_content_\w+\b", code)):
            if name not in (ABI, PROVIDER_SERVICE):
                yield name, "Forbidden", f"reference {word}"
        if not mod:
            for kind, pattern in LEGACY_NAMES.items():
                if own != kind and any(marker in code for marker in LEGACY_MARKERS[kind]):
                    for word in set(pattern.findall(code)) - MENU_NAMES - STAGE_REGISTRATION.get(name, set()):
                        yield name, kind, f"reference {word}"


def check_sources(root, side, manifest):
    expected = {(path, kind, edge) for path, kind, edges in manifest["allow"]
                if path.startswith(HOST if side == "host" else GAME) for edge in edges}
    actual = set(source_edges(root, side, manifest["owners"]))
    errors = [f"{path}: {kind}: {edge}" for path, kind, edge in sorted(actual)
              if kind == "Forbidden" or (path, kind, edge) not in expected]
    errors.extend(f"{path}: stale {kind} allowance: {edge}" for path, kind, edge in sorted(expected - actual))
    return errors


def read_manifest(root):
    return json.loads((root / "tools/mod_boundary_allowlist.json").read_text(encoding="utf-8"))


def patch_errors(root, patch):
    """Check the post-image of native patch hunks against the same source fence."""
    sources_in_patch = defaultdict(list)
    name = None
    in_hunk = False
    for line in patch.decode("utf-8", errors="replace").splitlines():
        if line.startswith("diff --git "):
            name = None
            in_hunk = False
        elif line.startswith("+++ b/"):
            path = line.removeprefix("+++ b/")
            if Path(path).suffix.lower() in SUFFIXES:
                name = "sourceport/extern/melee/" + path
        elif line.startswith("@@ "):
            in_hunk = True
            if name:
                sources_in_patch[name].append("")
        elif name and in_hunk and line.startswith((" ", "+")):
            sources_in_patch[name].append(line[1:])
    manifest = read_manifest(root)
    allowed = {(path, kind, edge) for path, kind, edges in manifest["allow"] for edge in edges}
    actual = source_edges(root, "game", manifest["owners"],
                          {path: "\n".join(lines) for path, lines in sources_in_patch.items()})
    return [f"{path}: {kind}: {edge}" for path, kind, edge in sorted(set(actual))
            if kind == "Forbidden" or (path, kind, edge) not in allowed]


def membership_errors(side, on, sources, owners, stages=True, music=True, textures=True, stage_skins=True):
    needed = ({f"port/mods/{name}" for name in MENU_FILES if name.endswith(".cpp")} if side == "host"
              else {"sourceport/game/mods/mu_mods_category_menus.c"})
    sources = set(filter(None, sources))
    texture_sources = {TEXTURE_PROVIDER} if side == "host" else set()
    registered = needed | STAGE_SOURCES[side] | MUSIC_SOURCES[side] | texture_sources | STAGE_SKIN_SOURCES[side]
    errors = [f"optional source is missing feature registration: {path}" for path in sorted(sources - registered)
              if optional_mod(path, owners)]
    for enabled, feature in ((on, needed), (stages, STAGE_SOURCES[side]),
                             (music, MUSIC_SOURCES[side]), (textures, texture_sources),
                             (stage_skins, STAGE_SKIN_SOURCES[side])):
        unexpected = feature - sources if enabled else feature & sources
        errors.extend(f"{'ON build is missing' if enabled else 'OFF build compiles'} source {path}"
                      for path in sorted(unexpected))
    return errors


def cached_value(build, key):
    match = re.search(rf"^{key}:[^=]+=(.*)$", (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.M)
    if not match:
        raise ValueError(f"{build}: missing {key} in CMake cache")
    return match[1].strip()


def game_dependencies(root, build, deps):
    """Pair Ninja's actual compiler dependency records with game object files."""
    inputs = {}

    @cache
    def source_name(line):
        return relative(root, build / line.strip())

    for record in deps.split("\n\n"):
        lines = record.splitlines()
        if not lines or not lines[0].startswith("CMakeFiles/melee_game.dir/"):
            continue
        if not lines[0].endswith("(VALID)") or len(lines) < 2:
            continue
        obj = lines[0].split(": #deps", 1)[0]
        paths = [source_name(line) for line in lines[1:]]
        inputs[obj] = (paths[0], set(filter(None, paths[1:])))
    return inputs


def host_objects(root, build, config):
    # MSBuild's generated projects are the actual configured source lists.
    inputs = {}
    includes = {}
    for record in (build / "port" / "mod-boundary" / config).glob("*.json"):
        data = json.loads(record.read_text(encoding="utf-8-sig"))["Data"]
        path = relative(root, Path(data["Source"]))
        includes[path] = {p for name in data["Includes"] if (p := relative(root, Path(name)))}
    runtime = "runtime"
    for target in ("melee_source", runtime, f"{runtime}_legacy_mods"):
        project = build / "port" / f"{target}.vcxproj"
        if not project.is_file():
            continue
        for item in ET.parse(project).findall(".//{*}ClCompile[@Include]"):
            path = Path(item.attrib["Include"])
            obj = (build / "port" / f"{target}.dir" / config / path.with_suffix(".obj").name)
            name = relative(root, path)
            if name and name.startswith(HOST) and (name not in includes or not obj.is_file()):
                raise ValueError(f"missing compiler dependency record or object for {name}")
            if obj.is_file():
                inputs[obj.relative_to(build).as_posix()] = (name, includes.get(name, set()))
    return inputs


def ninja_host_objects(root, build, config):
    """Match the configured host sources to the dependencies recorded by MSVC and Ninja."""
    targets = {"melee_source.dir", "runtime.dir", "runtime_legacy_mods.dir",
               "runtime_ns.dir", "runtime_ns_legacy_mods.dir"}
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    ninja = cached_value(build, "CMAKE_MAKE_PROGRAM")
    multi_config = cached_value(build, "CMAKE_GENERATOR") == "Ninja Multi-Config"
    deps = subprocess.check_output([ninja, "-t", "deps"], cwd=build, text=True, errors="replace")
    dependency_paths = {}

    @cache
    def source_name(line):
        return relative(root, build / line.strip())

    for record in deps.split("\n\n"):
        lines = record.splitlines()
        if not lines:
            continue
        first, *lines = lines
        obj, separator, metadata = first.partition(": #deps ")
        if separator and metadata.endswith("(VALID)"):
            dependency_paths[Path(obj)] = set(filter(None, map(source_name, lines)))
    inputs = {}
    for entry in commands:
        obj = (build / entry["output"]).relative_to(build)
        if obj.suffix != ".obj":
            continue
        parts = obj.parts
        if len(parts) < 4 or parts[:2] != ("port", "CMakeFiles") or parts[2] not in targets:
            continue
        if multi_config and parts[3] != config:
            continue
        name = relative(root, Path(entry["directory"]) / entry["file"])
        if name and name.startswith(HOST) and (obj not in dependency_paths or not (build / obj).is_file()):
            raise ValueError(f"missing compiler dependency record or object for {name}")
        if (build / obj).is_file():
            inputs[obj.as_posix()] = (name, dependency_paths.get(obj, set()))
    return inputs


def link_errors(side, on, link_map, stages=True, music=True, textures=True, stage_skins=True):
    files = MENU_FILES - {"menu_archives.h", "menu_archive_release.inc"}
    if side == "host":
        # Ninja keeps the C++ extension in the object file name written to the map.
        link_map = link_map.replace(".cpp.obj", ".obj")
        required = {"named_archive_scope_command", "read_named_content", "mu_content_prepare_match"}
        if on or stages:
            required.add("dat_archive_normalize.obj")
        if on:
            required.add("mu_content_services")
        files = {Path(name).stem + ".obj" for name in files if name.endswith(".cpp")}
        symbols = {"menu_mods@"}
    else:
        required = {"DVDConvertPathToEntrynum"}
        files = {"mu_mods_category_menus.c.obj", "mu_mods_category_menus.c.o"}
        symbols = {"mu_mods_category_extra"}
    errors = [f"link map missing {name}" for name in sorted(required) if name not in link_map]
    if on and side == "host":
        errors.extend(f"ON link map missing {name}" for name in sorted(files) if name not in link_map)
    if on and side == "game" and not any(name in link_map for name in files):
        errors.append("ON link map missing the menu category object")
    if not on:
        errors.extend(f"OFF link map contains {name}" for name in sorted(files | symbols) if name in link_map)
    for path in sorted(STAGE_SOURCES[side]):
        expected = {Path(path).stem + ".obj"} if side == "host" else {Path(path).name + ".obj", Path(path).name + ".o"}
        present = any(name in link_map for name in expected)
        if present != stages:
            errors.append(f"{'ON link map missing' if stages else 'OFF link map contains'} {path}")
    for path in sorted(STAGE_SKIN_SOURCES[side]):
        expected = {Path(path).stem + ".obj"} if side == "host" else {Path(path).name + ".obj", Path(path).name + ".o"}
        present = any(name in link_map for name in expected)
        if present != stage_skins:
            errors.append(f"{'ON link map missing' if stage_skins else 'OFF link map contains'} {path}")
    if not stage_skins:
        for symbol in ("@stage_skins@host@@", "plan_stage_skin", "mu_mods_category_stages",
                       "mu_stage_skin_match", "mu_stage_skin_cycle"):
            if symbol in link_map:
                errors.append(f"OFF link map contains {symbol}")
    if side == "host":
        if music != ("music_packs.obj" in link_map):
            errors.append(f"{'ON link map missing' if music else 'OFF link map contains'} music_packs.obj")
        if not music and "music_packs@" in link_map:
            errors.append("OFF link map contains music_packs symbols")
        if textures != ("texture_packs.obj" in link_map):
            errors.append(f"{'ON link map missing' if textures else 'OFF link map contains'} texture_packs.obj")
        if not textures and "texture_packs@" in link_map:
            errors.append("OFF link map contains texture_packs symbols")
        if "base_name@texture_replacements" not in link_map:
            errors.append("link map missing shared texture identity")
        if "start_song@jukebox" not in link_map:
            errors.append("link map missing stock track playback")
    elif stage_skins and not all(symbol in link_map for symbol in ("mu_stage_skin_match", "mu_stage_skin_cycle")):
        errors.append("link map missing the stage skin plugin entry points")
    if not stages:
        for symbol in ("mu_mods_category_new_stages", "new_stages@", "mu_new_stages_enter"):
            if symbol in link_map:
                errors.append(f"OFF link map contains {symbol}")
    return errors


def object_symbols(build, nm, objects, mode):
    """Read the same global symbol table with fewer nm launches."""
    batch = []
    characters = 0
    for obj in objects:
        # Leave room for quoting and the executable, within Windows' command-line limit.
        if batch and characters + len(obj) > 24000:
            yield from symbol_batch(build, nm, batch, mode)
            batch = []
            characters = 0
        batch.append(obj)
        characters += len(obj) + 4
    if batch:
        yield from symbol_batch(build, nm, batch, mode)


def symbol_batch(build, nm, batch, mode):
    output = subprocess.check_output([nm, "-P", "-g", mode, *batch], cwd=build, text=True, errors="replace")
    obj = batch[0]
    for line in output.splitlines():
        if line.endswith(":"):
            obj = line[:-1]
        elif line.strip():
            symbol, kind, *_ = line.split()
            yield obj, symbol, kind


def object_errors(build, nm, inputs, side, owners):
    # Preserve the feature-aware audit while asking GNU nm only for symbols it uses.
    undefined_kinds = ("U", "w", "v")
    modules, engine = [], []
    for obj, (path, _) in inputs.items():
        if path and optional_mod(path, owners):
            modules.append(obj)
        elif path and path != WIRING and path.startswith(HOST if side == "host" else GAME):
            engine.append(obj)
    definitions = {symbol for _, symbol, kind in object_symbols(build, nm, modules, "--defined-only")
                   if kind not in undefined_kinds}
    if not definitions:
        return []
    users = defaultdict(set)
    for obj, symbol, kind in object_symbols(build, nm, engine, "--undefined-only"):
        if kind in undefined_kinds and symbol in definitions:
            users[inputs[obj][0]].add(symbol)
    errors = []
    for path, refs in sorted(users.items()):
        if path == WIRING or optional_mod(path, owners):
            continue
        for symbol in sorted(refs & definitions):
            if GALLERY_SLOT.get(path, "\0") in symbol or any(word in symbol for word in STAGE_REGISTRATION.get(path, ())):
                continue
            # Exclude compiler-emitted C++ library template instantiations.
            if side == "host" and symbol.startswith("??") and "menu_mods@" not in symbol and "new_stages@" not in symbol:
                continue
            errors.append(f"{path}: undefined reference to optional mod symbol {symbol}")
    return errors


def check_build(root, side, build, link_map, config, nm, owners):
    on = cached_value(build, "MU_MENU_ARCHIVES") == "ON"
    stages = cached_value(build, "MU_NEW_STAGES") == "ON"
    music = side == "host" and cached_value(build, "MU_MUSIC_PACKS") == "ON"
    textures = side == "host" and cached_value(build, "MU_TEXTURE_PACKS") == "ON"
    stage_skins = cached_value(build, "MU_STAGE_SKINS") == "ON"
    errors = link_errors(side, on, link_map.read_text(encoding="utf-8", errors="replace"),
                         stages, music, textures, stage_skins)
    if side == "game":
        ninja = cached_value(build, "CMAKE_MAKE_PROGRAM")
        deps = subprocess.check_output([ninja, "-t", "deps"], cwd=build, text=True, errors="replace")
        inputs = game_dependencies(root, build, deps)
        configured = (build / "native-game-sources.txt").read_text(encoding="utf-8").splitlines()
        configured_paths = {relative(root, build / source) for source in configured}
        inputs = {obj: data for obj, data in inputs.items() if data[0] in configured_paths}
        compiled = {path for path, _ in inputs.values()}
        for source in configured:
            path = relative(root, build / source)
            if path and path.startswith(GAME) and Path(path).suffix in (".c", ".cpp") and path not in compiled:
                errors.append(f"missing compiler dependency record for {path}")
    elif cached_value(build, "CMAKE_GENERATOR").startswith("Ninja"):
        inputs = ninja_host_objects(root, build, config)
    else:
        inputs = host_objects(root, build, config)
    if not inputs:
        errors.append(f"{build}: no configured {side} objects")
    errors.extend(membership_errors(side, on, (path for path, _ in inputs.values()), owners, stages,
                                    music, textures, stage_skins))
    for path, includes in inputs.values():
        if not path:
            continue
        if path == WIRING or optional_mod(path, owners):
            continue
        for header in includes:
            if optional_mod(header, owners) and (path, header) != SHARED_RELEASE_ROW:
                errors.append(f"{path}: compiler resolved a dependency on {header}")
    if nm:
        errors.extend(object_errors(build, nm, inputs, side, owners))
    return errors


def test_lint():
    with tempfile.TemporaryDirectory(prefix="mod_boundary_") as scratch:
        root = Path(scratch)
        header = root / "port/mods/menu_archives.h"
        host = root / "port/app/fixture.cpp"
        header.parent.mkdir(parents=True)
        host.parent.mkdir(parents=True)
        header.touch()
        cases = {
            '#include "../mods/menu_archives.h"\n': "include port/mods/menu_archives.h",
            '#include "../mods/missing.h"\n': "unresolved mod include",
            "void fixture() { host::menu_mods::configure(); }": "reference menu_mods",
        }
        for code, expected in cases.items():
            host.write_text(code, encoding="ascii")
            errors = check_sources(root, "host", {"allow": [], "owners": {}})
            if not any(expected in error for error in errors):
                raise ValueError(f"negative lint fixture did not report {expected}")
        private = host.with_name("private.h")
        private.touch()
        adapter = header.with_suffix(".cpp")
        adapter.write_text('#include "private.h"\n', encoding="ascii")
        errors = check_sources(root, "host", {"allow": [], "owners": {}})
        if not any("include private engine header" in error for error in errors):
            raise ValueError("negative lint fixture accepted a menu adapter's private engine include")
        adapter.unlink()
        host.write_text("", encoding="ascii")
        manifest = {"allow": [["port/app/fixture.cpp", "New Stages", ["reference read_new_stage"]]], "owners": {}}
        if not any("stale" in error for error in check_sources(root, "host", manifest)):
            raise ValueError("negative lint fixture accepted a stale allowance")
        if not any("OFF link map contains" in error for error in link_errors(
                "game", False, "DVDConvertPathToEntrynum mu_mods_category_menus.c.obj")):
            raise ValueError("negative lint fixture accepted a menu object in an OFF map")
        if not any("OFF link map contains" in error for error in link_errors(
                "game", True, "DVDConvertPathToEntrynum mu_new_stages.c.obj mu_mods_category_menus.c.obj", False)):
            raise ValueError("negative lint fixture accepted a stage object in an OFF map")
        if not any("OFF link map contains music_packs.obj" in error for error in link_errors(
                "host", True, "music_packs.obj", music=False)):
            raise ValueError("negative lint fixture accepted a music pack object in an OFF map")
        if not any("OFF link map contains texture_packs.obj" in error for error in link_errors(
                "host", True, "texture_packs.obj", textures=False)):
            raise ValueError("negative lint fixture accepted a texture pack object in an OFF map")
        if not any("OFF link map contains port/mods/stage_skin_provider.cpp" in error for error in link_errors(
                "host", True, "stage_skin_provider.obj", stage_skins=False)):
            raise ValueError("negative lint fixture accepted a stage skin provider in an OFF map")
        if any("OFF link map contains" in error for error in link_errors(
                "host", True, "??_C@_0BD@MIHBJBEE@random_stage_skins@", stage_skins=False)):
            raise ValueError("the OFF link audit rejected the saved stage skin setting")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("side", choices=("host", "game"))
    parser.add_argument("--build", type=Path)
    parser.add_argument("--link-map", type=Path)
    parser.add_argument("--image", type=Path, help="built image associated with the link map")
    parser.add_argument("--config", default="Release")
    parser.add_argument("--nm")
    args = parser.parse_args()
    if bool(args.build) != bool(args.link_map):
        parser.error("--build and --link-map must be used together")
    if args.image and not args.build:
        parser.error("--image requires --build")
    try:
        test_lint()
        manifest = read_manifest(ROOT)
        errors = check_sources(ROOT, args.side, manifest)
        if args.build:
            if args.image:
                if not args.image.is_file():
                    raise ValueError(f"missing built image {args.image}")
                if args.link_map.stat().st_mtime > args.image.stat().st_mtime + 5:
                    raise ValueError(f"{args.link_map} is newer than its image {args.image}")
            nm = args.nm
            if not nm:
                nm = (cached_value(args.build, "CMAKE_NM") if args.side == "game"
                      else shutil.which("llvm-nm") or shutil.which("nm"))
            errors += check_build(ROOT, args.side, args.build.resolve(), args.link_map, args.config, nm,
                                  manifest["owners"])
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"mod boundary: {exc}", file=sys.stderr)
        return 1
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"{args.side} mod boundary passed ({'source and build artifacts' if args.build else 'source'})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
