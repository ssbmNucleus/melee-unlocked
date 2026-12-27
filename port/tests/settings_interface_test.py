"""Exercise the headless executable and audit the INI keys it accounts for."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=Path)
parser.add_argument("store_test", type=Path)
parser.add_argument("group", nargs="?", choices=("values", "platforms", "files"))
parser.add_argument("--no-music-packs", action="store_true")
parser.add_argument("--no-texture-packs", action="store_true")
args = parser.parse_args()
EXE, STORE_TEST = args.exe.resolve(), args.store_test.resolve()
PORT = Path(__file__).resolve().parents[1]
ENV = {**os.environ, "MELEE_AGENT_COPY": "1"}
from settings_merge_test import start_writer, wait_ready, resume_writer

WINDOWS = os.name == "nt"


def command(path, edits=None, error=None, *, error_code=2, extra=(), fixture=None, exe=EXE):
    op = "describe" if edits is None else "apply"
    data = edits if isinstance(edits, str) or edits is None else json.dumps(edits)
    entry = [STORE_TEST, f"--interface-test-{fixture}"] if fixture else [exe]
    result = subprocess.run(
        [*entry, "--settings-interface", op, "--settings-path", path, "--no-dialogs", *extra],
        input=data, capture_output=True, text=True, encoding="utf-8",
        cwd=path.parent, env=ENV, timeout=5,
    )
    if error is not None:
        assert result.returncode == error_code and not result.stdout and error in result.stderr, result
        return
    assert result.returncode == 0 and not result.stderr, result.stderr
    response = json.loads(result.stdout)
    assert response["version"] == 1
    return response


def rows(response):
    result = {row["id"]: row for row in response["settings"]}
    assert len(result) == len(response["settings"])
    return result


def edit(key, value):
    return {"id": key, "value": value}


def choices(row):
    return {choice["value"]: choice for choice in row["choices"]}


def rejects(path, row, value, reason, **kwargs):
    assert row["reason"] == reason, row
    before = path.read_bytes()
    command(path, [edit("volume", 31), edit(row["id"], value)], error=f"'{row['id']}': {reason}", **kwargs)
    assert path.read_bytes() == before


def rejects_choice(path, row, value, reason, **kwargs):
    choice = choices(row)[value]
    assert choice["available"] is False
    rejects(path, {**choice, "id": row["id"]}, value, reason, **kwargs)


# Options owned by other features, and stored implementation and compatibility state.
EXCLUDED_KEYS = {
    "In-game options, Practice and mod management": """
        color_overlays cpu_ai doubleslobbies rotationhosted rotationurl rotationport onlineautolcancel onlineitems
        onlinesquad opponentskins practicecpu practiceopens rankdisplay show_hitboxes
        modsfighters modsmenus modsnewstages modsparticles
    """,
    "Removed or migrated options": """
        discord_app_id early_inputs early_inputs2 editdevice editdevice_follow inputoverlayport
        labskipscene labview onlineframeprotection pathtracing rayreconstruction rumble
    """,
    "Bookkeeping, hidden diagnostics and a build-dependent service": """
        advancedvideo advancedoverlays discordon flickerscan showvram vrrfound vulkanfound vulkandefault
    """,
}
EXCLUDED_PREFIXES = {
    "Removed settings": {"rtx", "look_lab_", "lab_colour_"},
    "Practice slots and controller overlay placement": {"practicecpuslot", "inputoverlayrect"},
    "Controller bindings, port routing and profiles": {"activeprofile", "key_", "pad_", "pad", "gc", "ds4", "swpro", "hid", "portname", "port"},
    "Per-family controller tuning": {"deadzone_", "radius_", "snapback_", "snapback_size_", "snapback_ms_", "trigger_"},
}
REPEATED_KEYS = {"texpackoff", "geckocode", "geckochosen"}
# Set in the game's Options screens and persisted through the settings store.
GAME_ONLY_KEYS = {"color_overlays", "rankdisplay"}


def check_loader_keys(registry):
    gx = PORT / "runtime/gx"
    source = (gx / "settings_file.cpp").read_text(encoding="utf-8")
    loader = source.split("static void load_settings(", 1)[1].split("void load_pc_settings(", 1)[0]
    controls = (gx / "settings_controls.cpp").read_text(encoding="utf-8")
    families = controls.split("static bool load_family_option(", 1)[1].split("std::string family_options_text(", 1)[0]
    controls = controls.split("bool load_controls_key(", 1)[1]
    parser = re.sub(r"//[^\n]*", "", "\n".join((loader, controls, families)))
    comparisons = re.findall(r'\bkey\s*==\s*"([^"]+)"(\s*\+)?', parser)
    keys = {key for key, concatenated in comparisons if not concatenated}
    audio_keys = source.split("} audio_keys[] = {", 1)[1].split("};", 1)[0]
    keys.update(re.findall(r'\{"([^"]+)", &AudioSettings::', audio_keys))
    prefixes = set(re.findall(r'key\.(?:rfind|compare)\((?:0,\s*\d+,\s*)?"([^"]+)"', parser))
    prefixes.update(key for key, concatenated in comparisons if concatenated)
    prefixes.remove("shield_colorp")
    keys.update(f"shield_colorp{i}" for i in range(1, 5))
    release = (PORT / "mods/release_scope.cpp").read_text(encoding="utf-8")
    release += (PORT / "mods/menu_archive_release.inc").read_text(encoding="utf-8")
    keys.update(re.findall(r'"(mods[a-z]+)",\s*(?:true|false)\b', release))
    declared = {key for row in registry.values() for key in row.get("storage_keys", [row["id"]])}
    excluded = set(" ".join(EXCLUDED_KEYS.values()).split())
    if args.no_music_packs:
        excluded.add("musicpacks")  # Keep the saved preference available to an enabled build.
    if args.no_texture_packs:
        excluded.update(("customtextures", "prefetchtextures"))
    unaccounted = keys - declared - excluded - REPEATED_KEYS
    assert not unaccounted, f"Unclassified INI keys: {sorted(unaccounted)}"
    # An exclusion only accounts for a key the loader reads: a stale or early entry hides nothing.
    assert excluded <= keys, f"Excluded keys the loader never reads: {sorted(excluded - keys)}"
    writer = source.split("static std::string serialize_settings(const RenderOptions& options, const AudioSettings* audio) {", 1)[1]
    unsaved = {key for key in GAME_ONLY_KEYS if f'"\\n{key} "' not in writer}
    assert not unsaved, f"Game-only keys the settings file never saves: {sorted(unsaved)}"
    assert GAME_ONLY_KEYS <= excluded and not GAME_ONLY_KEYS & declared, (
        f"Game-only keys must be excluded and absent from the interface: {sorted(GAME_ONLY_KEYS & declared)}")
    expected_prefixes = set().union(*EXCLUDED_PREFIXES.values())
    assert prefixes == expected_prefixes, (prefixes - expected_prefixes, expected_prefixes - prefixes)


def check_defaults_and_limits(root):
    path = root / "port-settings.ini"
    description = command(path)
    registry = rows(description)
    assert not path.exists()
    assert ("musicpacks" in registry) == (not args.no_music_packs)
    for key in ("customtextures", "prefetchtextures"):
        assert (key in registry) == (not args.no_texture_packs), key
    actions = {action["id"] for action in description["actions"]}
    for action in ("open_texture_packs", "texture_prefetch_progress"):
        assert (action in actions) == (not args.no_texture_packs), action
    assert ("open_music_packs" in {action["id"] for action in description["actions"]}) == (not args.no_music_packs)
    assert {"toggle", "choice", "number", "slider", "color", "text", "path"} == {r["type"] for r in registry.values()}
    assert registry["vsync"]["value"] is False
    aspect = registry["aspect_ratio"]
    assert [row["id"] for row in registry.values() if row["label"] == "Aspect ratio"] == ["aspect_ratio"]
    assert not {"aspect", "truewidescreen"} & registry.keys()
    assert aspect["value"] == aspect["default"] == 0
    assert [c["label"] for c in aspect["choices"]] == [
        "Native (73:60)", "4:3", "16:9", "16:10", "Fill my screen", "Custom"]
    assert registry["volume"]["value"] == 70
    mute = registry["music_muted"]
    assert (mute["tab"], mute["group"], mute["type"], mute["applies"], mute["default"]) == (
        "Audio", "Volume", "toggle", "live", False)
    assert mute["order"] == registry["music"]["order"] + 1
    assert registry["quality"]["value"] == 2
    unsupported = {
        "controller_devices", "controller_capture", "controller_profiles", "phobgcc", "add_gecko_code",
        "vram_usage",
    }
    assert {r["id"] for r in description["actions"] if not r["supported"]} >= unsupported
    assert all(row["value"] == row["default"] for row in registry.values())
    command(path, [edit(r["id"], r["value"]) for r in registry.values()])
    assert not path.exists()
    check_loader_keys(registry if WINDOWS else rows(command(path, fixture="windows")))

    # Ranges and ignored-value defaults from load_settings, with both raw and command inputs.
    limits = {
        "truewscustomw": (1, 100, 21), "truewscustomh": (1, 100, 9),
        "music": (0, 100, None), "volume": (0, 100, None), "audio_buffer_ms": (5, 120, None),
        "slippi_spectator_port": (1, 65535, None), "stockhudscale": (75, 175, None),
        "damagehudscale": (75, 175, None), "screenshake": (0, 200, None), "inputoverlaystick": (1, 10, None),
        "stick_modifier_percent": (10, 100, None),
    }
    assert limits.keys() == {row["id"] for row in registry.values() if row["type"] in {"number", "slider"}}
    for key, (low, high, _) in limits.items():
        assert (registry[key]["min"], registry[key]["max"]) == (low, high), key
    for index, direction in ((0, -1), (1, 1)):
        raw_values = {key: bounds[index] + direction for key, bounds in limits.items()}
        path.write_text("".join(f"{key} {value:g}\n"
                                for key, value in raw_values.items()), encoding="utf-8")
        loaded = rows(command(path))
        for key, bounds in limits.items():
            expected = bounds[index] if bounds[2] is None else bounds[2]
            assert loaded[key]["value"] == expected, (key, raw_values[key], loaded[key]["value"], expected)
            command(path, [edit(key, raw_values[key])], error=key)
    clamped = {"audio_mode": 3, "cpu_tech": 5, "cpu_getup": 5, "cpu_di": 3, "cpu_sdi": 6,
               "quickchat": 2, "portcolour1": 3, "portcolour2": 3,
               "lcancel_flash_mode": 6}
    if not WINDOWS:
        clamped["audio_mode"] = 0
    path.write_text("".join(f"{key} 99999\n" for key in clamped) + "fps 2001\naudio_asio_buffer 2049\n",
                    encoding="utf-8")
    loaded = rows(command(path))
    for key, expected in clamped.items():
        assert loaded[key]["value"] == expected, key
    assert loaded["fps"]["value"] == 2000
    if WINDOWS:
        assert loaded["audio_asio_buffer"]["value"] == 2048

    path.write_text("fps inf\nmusic_muted 0\nmusic_muted 1\nmusic_muted\n", encoding="utf-8")
    loaded = rows(command(path))
    assert loaded["fps"]["value"] == -1
    assert choices(loaded["quality"])[4]["read_only"] is True
    assert loaded["music_muted"]["value"] is True


def check_edits(root):
    path = root / "port-settings.ini"
    original = (b"# retained comment\r\nvolume   24\r\nfuture_key  with spaces\r\n"
                b"borderart Old border.mp4\r\nborderedge 0\r\nvsync 1\r\nwidescreen 1\r\ncommunity_codes 80000000\r\n"
                b"onlinedelay 7\r\ninputoverlayports 10\r\n"
                b"advancedvideo 1\r\nadvancedoverlays 1\r\nmodsparticles 0\r\nunknown_at_end x")
    path.write_bytes(original)
    current = rows(command(path))
    assert current["borderart"]["value"] == "Old border.mp4" and current["borderedge"]["value"] == 0
    assert current["vsync"]["value"] is False and current["aspect_ratio"]["value"] == 2
    assert not {"advancedvideo", "advancedoverlays", "modsparticles"} & current.keys()
    assert [current[f"inputoverlayports.p{i}"]["value"] for i in range(1, 5)] == [False, True, False, True]
    command(path, [edit(r["id"], r["value"]) for r in current.values()])
    assert path.read_bytes() == original

    for key, invalid in (("vsync", 1), ("shield_colorp1", "#gg0000"), ("window", "450x200"),
                         ("fps", 10), ("blockcode1", "ABCDEFGHIJKLMNOPQ"),
                         ("missing", 0)):
        command(path, [edit("volume", 35), edit(key, invalid)], error=key)
        assert path.read_bytes() == original
    command(path, "[", error="JSON array")
    assert path.read_bytes() == original

    updates = [
        edit("vsync", True), edit("volume", 35), edit("music", 40), edit("music_muted", True),
        edit("quality", 0), edit("fps", 144),
        edit("fullscreen", 2), edit("aspect_ratio", 5), edit("truewscustomw", 22),
        edit("antialiasing", 3), edit("onlinedelay", 3), edit("audio_mode", 1), edit("stockhudscale", 120),
        edit("palstockicons", True), edit("blockcode1", "abc#123"),
        edit("shield_colorp1", "#003c03"), edit("shield_color_online", "PORT"),
        edit("borderart", "A border.png"), edit("nana_percent", True),
        edit("inputoverlay", True), edit("inputoverlayports.p1", True), edit("inputoverlayports.p2", False),
        edit("lcancel_flash_mode", 6),
    ]
    values = command(path, updates)["values"]
    assert values == {key: row["value"] for key, row in rows(command(path)).items()}
    for key, expected in {
        "borderart": "A border.png", "borderedge": 0,
        "vsync": True, "volume": 35, "music": 40, "music_muted": True,
        "fps": 144, "fullscreen": 2, "aspect_ratio": 5,
        "truewscustomw": 22, "antialiasing": 3, "onlinedelay": 3, "audio_buffer_ms": 30,
        "stockhudscale": 85, "palstockicons": True, "blockcode1": "ABC#123",
        "shield_colorp1": "#003C03", "shield_color_online": "PORT", "nana_percent": True, "lcancel_flash_mode": 6,
        "inputoverlayports.p4": True,
    }.items():
        assert values[key] == expected, (key, values[key], expected)
    text = path.read_text(encoding="utf-8")
    changed = path.read_bytes()
    if WINDOWS:
        assert changed.endswith(b"\r\n") and b"\n" not in changed.replace(b"\r\n", b"")
    else:
        assert changed.endswith(b"\n")
    assert all(kept in text for kept in (
        "# retained comment", "future_key  with spaces", "vsyncchoice 1", "aspect_ratio 5",
        "community_codes 80004000", "inputoverlayports 9", "unknown_at_end x",
        "advancedvideo 1", "advancedoverlays 1", "modsparticles 0",
        "music 40", "music_muted 1",
    ))
    assert not {"aspect", "widescreen", "truewidescreen", "truewsaspect"} & {
        line.split()[0] for line in text.splitlines() if line.split()}
    for old, expected in (
        ("aspect 3", 2),
        ("aspect 4", 4),
        ("aspect 3\ntruewidescreen 1\ntruewsaspect 3", 4),
        ("truewidescreen 1\ntruewsaspect 2\ntruewscustomw 23\naspect 4", 5),
        ("aspect_ratio 0\naspect 4\nwidescreen 1", 0),
    ):
        path.write_text(old, encoding="utf-8")
        assert rows(command(path))["aspect_ratio"]["value"] == expected
        assert command(path, [edit("volume", 35)])["values"]["aspect_ratio"] == expected
        saved = path.read_text(encoding="utf-8").splitlines()
        assert [line for line in saved if line.startswith("aspect")] == [f"aspect_ratio {expected}"]
        assert all(line.split()[0] not in {"widescreen", "truewidescreen", "truewsaspect"} for line in saved)

    path.write_text("onlinedelay 7\noffline_delay_frames 4\noffline_delay 1\nonlinedelayauto 1\n", encoding="utf-8")
    delays = [row for row in rows(command(path)).values() if row["group"] == "Input delay"]
    assert len(delays) == 1
    delay = delays[0]
    assert delay["label"] == "Input delay" and delay["value"] == delay["default"] == 2
    assert list(choices(delay)) == list(range(1, 10))
    command(path, [edit("onlinedelay", 0)], error="onlinedelay")
    assert command(path, [edit("volume", 35)])["values"]["onlinedelay"] == 2
    assert [line for line in path.read_text(encoding="utf-8").splitlines() if "delay" in line] == ["onlinedelay 2"]
    path.write_text("onlinedelayauto 1\nonlinedelay 7\n", encoding="utf-8")
    assert command(path, [edit("onlinedelay", 9)])["values"]["onlinedelay"] == 9
    assert path.read_text(encoding="utf-8").splitlines() == ["onlinedelay 9"]


def check_dynamic_and_merge(root):
    (root / "TexturePacks/A test pack").mkdir(parents=True)
    path = root / "port-settings.ini"
    path.write_text("volume 24\nfuture_setting words go here\n", encoding="utf-8")
    gecko = root / "GeckoCodes.ini"
    gecko.write_text("[Gecko]\n$Read-only example\n00000000 00000000\n", encoding="utf-8")
    registry = rows(command(path))
    pack = "texpackoff:A test pack"
    if args.no_texture_packs:
        assert pack not in registry
        saved = "customtextures 1\nprefetchtextures 0\ntexpackoff A test pack\n"
        path.write_text(saved + "volume 24\n", encoding="utf-8")
        assert command(path, [edit("volume", 33)])["values"]["volume"] == 33
        assert all(line in path.read_text(encoding="utf-8").splitlines() for line in saved.splitlines())
        command(path, [edit(pack, True)], error=f"'{pack}'")
        return
    assert registry[pack]["default"] is True
    assert registry["geckocode:Read-only example"]["editable"] is False
    # The existing writer has already loaded its settings when the CLI saves.
    writer = start_writer(STORE_TEST, "--pc-writer", path, cwd=root, env=ENV)
    try:
        wait_ready(writer, 6)
        command(path, [edit(pack, False), edit("volume", 33), edit("lcancel_flash_mode", 1)])
        resume_writer(writer)
        assert writer.wait(timeout=6) == 0
    finally:
        if writer.poll() is None:
            writer.kill()
            writer.wait(timeout=6)
    values = command(path, [])["values"]
    assert values[pack] is False and values["volume"] == 38 and values["lcancel_flash_mode"] == 1
    assert "future_setting words go here" in path.read_text(encoding="utf-8")
    values = command(path, [edit(pack, True), edit("customtextures", True), edit("prefetchtextures", False)])["values"]
    assert values[pack] is True and values["customtextures"] is True and values["prefetchtextures"] is False


def check_parser_and_platforms(root):
    path = root / "port-settings.ini"
    # The macOS app must deliver these raw arguments, before its launcher appends profile flags.
    assert rows(command(path))["volume"]["value"] == 70
    assert list(root.iterdir()) == []
    for flag in ("--user-dir", "--card-dir", "--replay-dir", "--log-file", "--shader-cache", "--sys-dir"):
        command(path, error=f"Unexpected or incomplete argument: {flag}", extra=(flag, str(root / "unused")))
    assert list(root.iterdir()) == []
    path.mkdir()
    command(path, error="Could not read settings file", error_code=1)
    path.rmdir()

    # Modes 0, 1 and 2 have separate behavior in
    # audio_sdl.cpp; mode 3 falls back to Auto and has no picker entry on SDL platforms.
    for platform in ((None, "linux", "macos") if WINDOWS else ("windows", None, "macos")):
        path.write_text("audio_mode 3\naudio_buffer_ms 17\n", encoding="utf-8")
        description = command(path, fixture=platform)
        registry = rows(description)
        audio = registry["audio_mode"]
        actions = {action["id"]: action for action in description["actions"]}
        # The platform described: the fixture's, or this machine's own for the real program (None).
        windows = platform == "windows" or (platform is None and WINDOWS)
        macos = platform == "macos" or (platform is None and sys.platform == "darwin")
        assert registry["audio_device"]["type"] == "choice"
        assert choices(registry["audio_device"])[""]["label"] == ("Windows default" if windows else "System default")
        # audio_mode 3 is ASIO on Windows, which uses its own driver; elsewhere it reads as Auto.
        assert registry["audio_device"].get("enabled", True) == (not windows)
        assert registry["rumble2"]["tab"] == "Controls" and registry["rumble2"]["type"] == "toggle"
        assert registry["audio_buffer_ms"]["value"] == 17
        if windows:
            expected = {0: "Auto: Windows shared (recommended)", 1: "Low latency: Windows shared",
                        2: "WASAPI exclusive", 3: "ASIO® (audio interface)"}
            assert audio["value"] == 3 and registry["audio_asio_driver"]["type"] == "choice"
            assert "audio_asio_buffer" in registry
            backends = {"vulkan": "Vulkan (default)", "d3d12": "Direct3D 12",
                        "d3d11": "Direct3D 11 (older GPUs and drivers)"}
        else:
            expected = {0: "Auto (recommended)", 1: "Low latency (adjustable buffer)",
                        2: "Low latency (fixed buffer)"}
            assert audio["value"] == 0 and "audio_asio_driver" not in registry
            assert "audio_asio_buffer" not in registry
            assert command(path, [edit("audio_mode", 2)], fixture=platform)["values"]["audio_mode"] == 2
            command(path, [edit("audio_mode", 3)], error="'audio_mode'", fixture=platform)
            backends = {"vulkan": "Vulkan (default)", "d3d12": "OpenGL"}
        assert {value: c["label"] for value, c in choices(audio).items()} == expected
        assert {value: c["label"] for value, c in choices(registry["backend"]).items()} == backends
        assert registry["backend"]["value"] == "vulkan"   # one default renderer on every platform
        assert choices(registry["backend"])["vulkan"].get("available", True)
        assert command(path, [edit("backend", "vulkan")], fixture=platform)["values"]["backend"] == "vulkan"
        assert command(path, [edit("backend", "d3d12")], fixture=platform)["values"]["backend"] == "d3d12"
        assert rows(command(path, fixture=platform))["backend"]["value"] == "d3d12"   # a pick survives a reload
        assert command(path, [edit("backend", "vulkan")], fixture=platform)["values"]["backend"] == "vulkan"
        values = command(path, [edit("audio_mode", 1), edit("audio_buffer_ms", 25)], fixture=platform)["values"]
        assert values["audio_mode"] == 1 and values["audio_buffer_ms"] == 25

    tabs = description["tabs"]
    assert [t["id"] for t in sorted(tabs, key=lambda t: t["order"])] == [
        "Video", "Audio", "Game", "Controls", "Overlays", "Gecko Codes"]
    groups = {tab["id"]: {g["id"]: g["order"] for g in tab["groups"]} for tab in tabs}
    assert groups["Video"]["Display"] < groups["Video"]["Image quality"] < groups["Video"]["Advanced"]
    entries = description["settings"] + description["actions"]
    assert len({row["order"] for row in entries}) == len(entries)
    assert all(isinstance(row["order"], int) and row["group"] in groups[row["tab"]] for row in entries)
    if not args.no_texture_packs:
        assert registry["customtextures"]["order"] < actions["open_texture_packs"]["order"] < actions["texture_prefetch_progress"]["order"]
    alternate, = registry["lcancel_flash_mode"]["also_in"]
    assert groups["Gecko Codes"][alternate["group"]] < groups["Gecko Codes"]["Your codes"]


def check_quality(root):
    path = root / "port-settings.ini"
    path.write_bytes(b"fps 147\r\nfuture_setting keep\r\n")
    prior = rows(command(path))
    assert prior["quality"]["value"] == 4 and choices(prior["quality"])[4]["read_only"] is True
    # Recipes from the Video control. Antialiasing 4 means 4x SSAA, and subframe 1 is Predict ahead.
    for preset, recipe in ((0, (1, 0, 1, 60, 0)), (1, (2, 0, 4, -1, 1)),
                           (2, (0, 0, 4, -1, 1)), (3, (0, 4, 16, -1, 1))):
        values = command(path, [edit("quality", preset)])["values"]
        assert values["quality"] == preset
        assert (values["scale"], values["antialiasing"], values["anisotropy"],
                values["fps"], values["subframe"]) == recipe
    assert "future_setting keep" in path.read_text(encoding="utf-8")

    retired = dict(
        framegen=1, fgmax=3, fgdynamic=1, dlss=11, lowspec_prev_dlss=11,
        hdroutput=1, hdrpaperwhite=200, hdrpeak=1000, reflex=2, reflexstats=1, reflexflash=1,
        custompreset="3 2 8 11 144 4", effects=2, lightweight=3, lowpoly=1,
        lowspec=1, lowspec_look=1, lowspec_prev_backend="d3d11", lowspec_prev_fps=144,
        lowspec_prev_scale=3, lowspec_prev_ssaa=2, lowspec_prev_anisotropy=8,
        lowspec_prev_effects=1, lowspec_prev_subframe=2,
        retro=1, look_fighter=2, look_stage=3, look_menus=4, look_unfiltered=1,
        look_full_models=1, look_cap_lifted=1, look_saved_fps=120, look_saved_subframe=1,
        look_colours=1, look_background=2, look_background_rgb="112233",
        crt_curve=1.8, shaderpreset="legacy.slangp",
        sharpness=0.5, ssao=0.5, brightness=1.2, contrast=1.3, vibrance=1.4,
        dumptextures=1, arcade_hitboxes=1, arcade_projectile_hitboxes=1,
        arcade_hitboxes_behind=1, arcade_camera_2d=1, arcade_combo_counter=1, arcade_backdrop=2,
        arcade_background_rgb="112233", arcade_grid_rgb="445566",
    )
    original = ("scale 1\nssaa 1\nanisotropy 1\nfps 60\nsubframe 0\nfuture_setting keep\n"
                + "".join(f"{key} {value}\n" for key, value in retired.items())
                + "crt_filter 2\nvideobackgrounds 0\nvolume 55\n").encode("utf-8")
    path.write_bytes(original)
    loaded = rows(command(path))
    assert loaded["quality"]["value"] == 0 and loaded["volume"]["value"] == 55
    assert loaded["videobackgrounds"]["value"] is False
    assert not (retired.keys() & loaded.keys())
    arcade = loaded["arcade_look"]
    assert arcade["type"] == "toggle" and arcade["label"] == "Arcade look" and arcade["value"] is False
    crt = loaded["crt_filter"]
    assert (crt["type"], crt["label"], crt["tab"], crt["group"]) == ("choice", "CRT look", "Video", arcade["group"])
    assert list(choices(crt)) == [0, 1, 2] and crt["default"] == 0 and crt["order"] == arcade["order"] + 1
    assert crt["applies"] == "live" and crt["value"] == 2   # kept from the version that last had it
    assert path.read_bytes() == original
    # No-op Apply leaves the old file byte-identical.
    command(path, [edit("volume", 55)])
    assert path.read_bytes() == original
    # A real Apply strips every retired key while preserving unrelated keys and settings after custompreset.
    values = command(path, [edit("volume", 56)])["values"]
    assert values["volume"] == 56 and values["quality"] == 0
    written = dict(line.split(maxsplit=1) for line in path.read_text(encoding="utf-8").splitlines())
    assert written["videobackgrounds"] == "0" and written["crt_filter"] == "2"
    assert not (retired.keys() & written.keys()) and written["future_setting"] == "keep" and written["volume"] == "56"

    before = path.read_bytes()
    command(path, [edit("quality", 4)], error="'quality'")
    assert path.read_bytes() == before

    for enabled in (True, False):
        values = command(path, [edit("arcade_look", enabled)])["values"]
        assert values["arcade_look"] is enabled
        assert rows(command(path))["arcade_look"]["value"] is enabled

    for look in (1, 2, 0):
        assert command(path, [edit("crt_filter", look)])["values"]["crt_filter"] == look
        assert rows(command(path))["crt_filter"]["value"] == look
    command(path, [edit("crt_filter", 3)], error="'crt_filter'")
    for unknown in ("3", "-1", "on"):
        path.write_text(f"crt_filter {unknown}\n", encoding="utf-8")
        assert rows(command(path))["crt_filter"]["value"] == 0


def check_availability(root):
    path = root / "port-settings.ini"
    copied_exe = root / EXE.name
    shutil.copy2(EXE, copied_exe)
    executable = {"exe": copied_exe}
    for cache in ("", "vulkanfound 1\n", "vulkanfound invalid\n"):
        # A file from before Vulkan was the default: its "backend d3d12" was written for everyone,
        # so it reads as Vulkan until the player picks a renderer; Direct3D 11 was always a pick.
        path.write_text("backend d3d12\n" + cache, encoding="utf-8")
        backend = rows(command(path, **executable))["backend"]
        assert backend["value"] == "vulkan" and choices(backend)["vulkan"].get("available", True) is True
        assert command(path, [edit("backend", "d3d12")], **executable)["values"]["backend"] == "d3d12"
        assert sorted(path.read_text(encoding="utf-8").splitlines()) == sorted(
            (cache + "backend d3d12\nvulkandefault 1\n").splitlines())
        assert rows(command(path, **executable))["backend"]["value"] == "d3d12"
        assert command(path, [edit("backend", "vulkan")], **executable)["values"]["backend"] == "vulkan"
        assert sorted(path.read_text(encoding="utf-8").splitlines()) == sorted(
            (cache + "backend vulkan\nvulkandefault 1\n").splitlines())
        path.write_text("backend d3d11\n" + cache, encoding="utf-8")
        assert rows(command(path, **executable))["backend"]["value"] == "d3d11"

    reason = "Vulkan needs a compatible Vulkan 1.3 graphics driver."
    path.write_text("backend d3d12\nvulkandefault 1\nvulkanfound 0\n", encoding="utf-8")
    rejects_choice(path, rows(command(path, **executable))["backend"], "vulkan", reason, **executable)
    path.write_text("backend vulkan\nvulkanfound 0\n", encoding="utf-8")
    backend = rows(command(path, fixture="linux"))["backend"]
    assert backend["value"] == "vulkan" and choices(backend)["vulkan"]["available"] is False
    assert rows(command(path, fixture="linux"))["crt_filter"].get("enabled", True)
    assert command(path, [edit("backend", "d3d12")], fixture="linux")["values"]["backend"] == "d3d12"
    # Every renderer but OpenGL, "d3d12" on Linux and Mac, draws the CRT look.
    reason = "The CRT look needs the Vulkan graphics backend."
    for platform in ("linux", "macos"):
        rejects(path, rows(command(path, fixture=platform))["crt_filter"], 1, reason, fixture=platform)
    for backend in ("d3d12", "d3d11"):
        path.write_text(f"backend {backend}\nvulkandefault 1\n", encoding="utf-8")
        assert rows(command(path, fixture="windows"))["crt_filter"].get("enabled", True)

    path.write_text("", encoding="utf-8")
    registry = rows(command(path, **executable))
    assert "offline only" in registry["audio_early_keyon"]["help"]
    if not args.no_texture_packs:
        for key, value in (("customtextures", True), ("prefetchtextures", False)):
            assert registry[key]["enabled"] is False
            rejects(path, registry[key], value, "None installed. Press + Add and drop a pack folder in.", **executable)


def check_sidecars(root):
    path = root / "port-settings.ini"
    names = ("Sidecar default", "Stale legacy choice", "New choice")
    sidecar = root / "GeckoCodes.ini"
    sidecar.write_text("[Gecko]\n" + "".join(f"${name}\n043D05C8 3F800000\n" for name in names)
                       + "[Gecko_Enabled]\n$Sidecar default\n", encoding="utf-8")
    path.write_text("geckochosen 0\n  geckocode\tStale legacy choice\ngeckocode Unknown\n", encoding="utf-8")
    ids = [f"geckocode:{name}" for name in names]
    registry = rows(command(path))
    assert [registry[id]["default"] for id in ids] == [True, False, False]
    assert [registry[id]["value"] for id in ids] == [True, False, False]
    assert "Never applied online or in replays" in registry[ids[0]]["help"]
    values = command(path, [edit(ids[2], True)])["values"]
    assert [values[id] for id in ids] == [True, False, True]
    assert sorted(path.read_text(encoding="utf-8").splitlines()) == [
        "geckochosen 1", "geckocode New choice", "geckocode Sidecar default"]
    path.write_text("geckochosen 1\ngeckocode Stale legacy choice\n", encoding="utf-8")
    registry = rows(command(path))
    assert [registry[id]["default"] for id in ids] == [True, False, False]
    assert [registry[id]["value"] for id in ids] == [False, True, False]


def check_replay_folder(root):
    """Game > Replays: the replay folder (any local folder, from a folder dialog) and Month folders.
    Both apply at the next launch; an unusable folder is refused with its reason and nothing is
    written; a folder on a drive that is not there is kept, with a warning."""
    path = root / "port-settings.ini"
    registry = rows(command(path))
    folder, month = registry["replay_folder"], registry["replay_month_folders"]
    assert (folder["tab"], folder["group"], folder["type"], folder["applies"], folder["picker"]) == (
        "Game", "Replays", "path", "next_launch", "folder"), folder
    assert (month["tab"], month["group"], month["type"], month["applies"]) == ("Game", "Replays", "toggle", "next_launch")
    assert month["order"] == folder["order"] + 1
    offline = registry["replay_offline"]
    assert (offline["tab"], offline["group"], offline["type"], offline["applies"]) == (
        "Game", "Replays", "toggle", "next_launch")
    assert offline["order"] == month["order"] + 1 and offline["value"] is offline["default"] is True
    command(path, [edit("replay_offline", False)])
    assert rows(command(path))["replay_offline"]["value"] is False
    assert (folder["value"], folder["default"], month["value"], month["default"]) == ("", "", False, False)
    assert [c["value"] for c in folder["choices"]] == [""] and "warning" not in folder

    chosen = root / "Replays é "   # the loader keeps a trailing space
    values = command(path, [edit("replay_folder", str(chosen)), edit("replay_month_folders", True)])["values"]
    assert values["replay_folder"] == str(chosen) and values["replay_month_folders"] is True
    text = path.read_text(encoding="utf-8")
    assert f"replay_folder {chosen}\n" in text and "replay_month_folders 1\n" in text, text
    described = rows(command(path))["replay_folder"]
    assert described["value"] == str(chosen) and [c["value"] for c in described["choices"]] == ["", str(chosen)]
    command(path, [edit("replay_month_folders", False)])
    assert "replay_month_folders 0\n" in path.read_text(encoding="utf-8")

    before = path.read_bytes()
    relative = "Replays\\Mine" if WINDOWS else "Replays/Mine"
    for value, reason in ((relative, "Choose a replay folder on this computer."),
                          ("\\\\server\\share\\Replays", "Network folders are unavailable for replays."),
                          (str(chosen) + "\nvsync 1", "value does not match"),
                          (" " + str(chosen), "value does not match")):
        command(path, [edit("volume", 31), edit("replay_folder", value)], error=f"'replay_folder': {reason}")
        assert path.read_bytes() == before, value

    if WINDOWS:
        import ctypes
        missing = next(f"{letter}:\\Melee Replays" for letter in "ZYXWVUTSRQPONMLKJIHGFEDCBA"
                       if ctypes.windll.kernel32.GetDriveTypeW(f"{letter}:\\") == 1)
        assert command(path, [edit("replay_folder", missing)])["values"]["replay_folder"] == missing
        kept = rows(command(path))["replay_folder"]
        assert kept["value"] == missing, kept
        assert kept["warning"] == "This replay folder is unavailable right now. Using the default folder.", kept
    assert command(path, [edit("replay_folder", "")])["values"]["replay_folder"] == ""
    assert "warning" not in rows(command(path))["replay_folder"]


def check_month_folders_default(root):
    """With nothing saved, Month folders shows the month folders this start uses: off by default, on
    with --replay-month-folders (what a plain start passes when the Slippi Launcher's monthly folders
    are on, and what F1 passes on to the settings window). Its key is written only when the box
    changes, and a saved 1 or 0 wins over the launch default."""
    path = root / "month-default.ini"
    path.write_text("volume 70\n", encoding="utf-8")
    monthly = ("--replay-month-folders",)

    month = rows(command(path))["replay_month_folders"]
    assert (month["value"], month["default"]) == (False, False), "nothing saved, default off"

    month = rows(command(path, extra=monthly))["replay_month_folders"]
    assert (month["value"], month["default"]) == (True, True), "nothing saved, default on"
    values = command(path, [edit("volume", 31), edit("replay_month_folders", True)], extra=monthly)["values"]
    assert values["replay_month_folders"] is True and values["volume"] == 31
    assert "replay_month_folders" not in path.read_text(encoding="utf-8"), "an unchanged box wrote its key"

    command(path, [edit("replay_month_folders", False)], extra=monthly)
    assert "replay_month_folders 0\n" in path.read_text(encoding="utf-8")
    assert rows(command(path, extra=monthly))["replay_month_folders"]["value"] is False, "saved 0 wins"
    command(path, [edit("replay_month_folders", True)])
    assert "replay_month_folders 1\n" in path.read_text(encoding="utf-8")
    assert rows(command(path))["replay_month_folders"]["value"] is True, "saved 1 wins"


GROUPS = {
    "values": (check_defaults_and_limits, check_edits, check_dynamic_and_merge),
    "platforms": (check_parser_and_platforms, check_quality, check_availability),
    "files": (check_sidecars, check_replay_folder, check_month_folders_default),
}

selected = [GROUPS[args.group]] if args.group else GROUPS.values()
with tempfile.TemporaryDirectory(prefix="settings-interface-", dir=Path.cwd()) as temp:
    root = Path(temp)
    for group in selected:
        for check in group:
            subdir = root / check.__name__
            subdir.mkdir()
            check(subdir)
print("Settings interface checks passed.")
