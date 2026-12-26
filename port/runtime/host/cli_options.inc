// SPDX-License-Identifier: GPL-3.0-or-later
// MU_CLI(availability, spelling, argument kind, traits, help, apply, prepare).
// Early readers generate metadata only. The startup parser also uses the handlers.
MU_CLI(All, "-h", Flag, kNoDialogs, "  Show this help (alias for --help).",)
MU_CLI(All, "--help", Flag, kNoDialogs, "  Show this help and exit. Use by itself.",)
MU_CLI(All, "--version", Flag, kNoDialogs, "  Print the bare version and exit.",)
MU_CLI(All, "--print-info", Flag, kNoDialogs, "  Print JSON build information, without a disc or window.",)
MU_CLI(All, "--prewarm-only", Flag, kNoDialogs | kPrewarmAccepts, "  Prepare the graphics cache in the normal launch directory, without a disc.\n"
     "    Exits: 0 complete, 2 no renderer, 3 write failed, 4 already running, 5 save timeout,\n"
     "           6 unsupported backend, 64 invalid arguments.")
MU_CLI(Win32, "--approve-plugin", Value, kNoDialogs | kPath | kPluginCli | kPluginCliReads, " <file.mufighter>  Approve this exact fighter plugin and print JSON.",)
MU_CLI(Win32, "--revoke-plugin", Value, kNoDialogs | kPluginCli | kPluginCliReads, " <sha256>  Revoke approval for this hash and print JSON.",)
MU_CLI(Win32, "--list-plugins", Flag, kNoDialogs | kPluginCli | kPluginCliReads, "  List fighter plugins and approvals as JSON.",)
MU_CLI(All, "--iso", Value, kPath | kPrewarmAccepts | kMacPath, " <path>  Open a Melee NTSC 1.02 disc.",
     APPLY(host::options.iso = value))
MU_CLI(All, "-e", Value, kPath | kMacPath, " <path>  Alias for --iso (Dolphin spelling).", APPLY(host::options.iso = value))
MU_CLI(All, "--frames", Value, kNone, " <count>  Exit after this many frames.",
     APPLY(host::options.frames = (uint32_t)std::strtoul(value, nullptr, 0)))
MU_CLI(All, "--fast", Flag, kNone, "  Run without normal frame pacing.", APPLY(host::options.fast = true))
MU_CLI(All, "--headless", Flag, kNoDialogs, "  Run without a renderer or window.", APPLY(opt.headless = true), prepare_hidden)
MU_CLI(All, "--hidden", Flag, kNoDialogs | kPrewarmAccepts | kSettingsInterface, "  Run with the game window hidden.",
     [](StartupOptions& opt, const std::string&, const char*) { opt.hidden = true; host::window_set_keep_hidden(); return kParseNext; }, prepare_hidden)
MU_CLI(All, "--threaded-renderer", Flag, kPrewarmAccepts, "  Run the renderer on its own thread.", APPLY(opt.threaded = true))
MU_CLI(All, "--fps", Value, kPrewarmAccepts, " <N|monitor|unlocked>  Set the display rate (requires a frame mode other than off).",
     [](StartupOptions& opt, const std::string&, const char* value) {
       const std::string v = value;
       opt.gfx.fps_cap = v == "unlocked" ? 0 : v == "monitor" ? -1 : std::atoi(v.c_str());
       if (v != "unlocked" && v != "monitor" &&
           (opt.gfx.fps_cap < 1 || v.find_first_not_of("0123456789") != std::string::npos))
         return kParseUsage;
       opt.threaded = true;
       opt.fps_requested = true;
       return kParseNext;
     })
MU_CLI(All, "--frame-mode", Value, kPrewarmAccepts, " <extrapolate|interpolate|authored|authored-interpolate|off>  Select subframe animation.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       std::string v = value;
       if (v == "extrapolate") opt.gfx.subframe = gx::SubFrameMode::Extrapolate;
       else if (v == "interpolate") opt.gfx.subframe = gx::SubFrameMode::Interpolate;
       else if (v == "authored") opt.gfx.subframe = gx::SubFrameMode::Authored;
       else if (v == "authored-interpolate") opt.gfx.subframe = gx::SubFrameMode::AuthoredInterpolate;
       else if (v == "off") opt.gfx.subframe = gx::SubFrameMode::Off;
       else return kParseUsage;
       opt.threaded = true;
       return kParseNext;
     }, [](StartupOptions& opt, const char*) { opt.explicit_frame_mode = true; })
MU_CLI(All, "--scale", Value, kNone, " <N|auto>  Set the internal resolution scale.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       const bool automatic = std::string_view(value) == "auto";
       opt.gfx.efb_scale = automatic ? 0 : std::atoi(value);
       if (!automatic && opt.gfx.efb_scale < 1) return kParseUsage;
       return kParseNext;
     })
MU_CLI(All, "--window", Value, kNone, " <WxH>  Set the window size.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       if (std::sscanf(value, "%dx%d", &opt.gfx.window_w, &opt.gfx.window_h) != 2 || opt.gfx.window_w < 320 || opt.gfx.window_h < 240)
         return kParseUsage;
       opt.gfx.window_pinned = true;
       return kParseNext;
     })
MU_CLI(All, "--aspect", Value, kNone, " <native|4:3|16:9|16:10|fill|W:H>  Set the picture shape.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       using gx::AspectMode;
       const auto aspect_dimension = [](std::string_view value) {
         int dimension = 0;
         const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), dimension);
         return error == std::errc{} && end == value.data() + value.size() && dimension >= 1 && dimension <= 100
             ? dimension : 0;
       };
       const std::string_view shape = value;
       if (shape == "native") opt.gfx.aspect = AspectMode::Native;
       else if (shape == "4:3") opt.gfx.aspect = AspectMode::Standard4_3;
       else if (shape == "16:9") opt.gfx.aspect = AspectMode::Wide16_9;
       else if (shape == "16:10") opt.gfx.aspect = AspectMode::Wide16_10;
       else if (shape == "fill") opt.gfx.aspect = AspectMode::Fill;
       else {
         const size_t colon = shape.find(':');
         if (colon != shape.npos) {
           const int width = aspect_dimension(shape.substr(0, colon));
           const int height = aspect_dimension(shape.substr(colon + 1));
           if (width && height) {
             opt.gfx.aspect = AspectMode::Custom;
             opt.gfx.custom_aspect_w = width;
             opt.gfx.custom_aspect_h = height;
             return kParseNext;
           }
         }
         std::fprintf(stderr, "--aspect <native|4:3|16:9|16:10|fill|W:H> (custom width and height: 1 to 100)\n");
         return 2;
       }
       return kParseNext;
     })
MU_CLI(All, "--fullscreen", Flag, kPrewarmAccepts, "  Start fullscreen.", APPLY(opt.gfx.fullscreen = true))
MU_CLI(All, "--backend", Value, kPrewarmAccepts, " <d3d12|d3d11|vulkan>  Select the graphics backend.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       std::string v = value;
       if (v == "d3d11" || v == "dx11" || v == "11") opt.gfx.api = gx::RenderApi::D3D11;
       else if (v == "vulkan" || v == "vk") opt.gfx.api = gx::RenderApi::Vulkan;
       else if (v == "d3d12" || v == "dx12" || v == "12") opt.gfx.api = gx::RenderApi::D3D12;
       else { std::fprintf(stderr, "--backend d3d12|d3d11|vulkan\n"); return 2; }
       return kParseNext;
     })
MU_CLI(All, "--vulkan-legacy-sdr", Flag, kPrewarmAccepts, "  Force the original Vulkan SDR presentation path on Windows.",
     APPLY(opt.gfx.vulkan_legacy_sdr = true))
MU_CLI(All, "--vsync", Flag, kNone, "  Enable vertical sync for this run.",
     [](StartupOptions& opt, const std::string&, const char*) { opt.gfx.vsync = true; opt.gfx.vsync_auto = false; return kParseNext; })
MU_CLI(All, "--flicker-scan", Flag, kNone, "  Enable the flicker scan.", APPLY(opt.gfx.flicker_scan = true))
MU_CLI(All, "--pin-phase", Value, kNone, " <number>  Pin the subframe phase.", APPLY(opt.gfx.pin_phase = std::atof(value)))
MU_CLI(All, "--frame-times", Value, kPath, " <file.csv>  Write presentation timings.", APPLY(opt.gfx.frame_times = value))
MU_CLI(All, "--capture", Value, kPath | kMacPath, " <file.ppm>  Set the frame capture output.", APPLY(opt.gfx.capture_path = value))
MU_CLI(All, "--capture-frame", Value, kNone, " <frame>  Capture a presented frame.",
     APPLY(opt.gfx.capture_frame = (uint32_t)std::strtoul(value, nullptr, 0)))
MU_CLI(All, "--capture-every", Value, kNone, " <frames>  Capture at a fixed interval.",
     APPLY(opt.gfx.capture_every = (uint32_t)std::strtoul(value, nullptr, 0)))
MU_CLI(All, "--capture-burst", Value, kNone, " <count>  Capture a burst of consecutive frames.",
     APPLY(opt.gfx.capture_burst = (uint32_t)std::strtoul(value, nullptr, 0)))
MU_CLI(All, "--capture-sim-frame", Value, kNone, " <frame>  Capture at a simulation frame.",
     APPLY(opt.gfx.capture_sim_frame = std::strtoull(value, nullptr, 0)))
MU_CLI(All, "--record-frame", Value, kNone, " <frame:file>  Write one presented frame's draws, state and textures for replay.\n"
     "    frame is a presented-frame number (1-based, as --capture-frame), or scene:<major>:<minor>\n"
     "    for the first presented frame of that scene. The file is the rest, drive letter included.",
     [](StartupOptions&, const std::string&, const char* value) {
       std::string error;
       if (!gx::frame_record::add_spec(value, &error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 2; }
       return kParseNext;
     })
MU_CLI(All, "--dump", Value, kPath, " <path>  Set the graphics dump output.", APPLY(opt.gfx.dump_path = value))
MU_CLI(All, "--dump-frame", Value, kNone, " <frame>  Select the frame to dump.",
     APPLY(opt.gfx.dump_frame = (uint32_t)std::strtoul(value, nullptr, 0)))
MU_CLI(All, "--shader-cache", Value, kPath | kPrewarmAccepts | kMacPath, " <path>  Use the specified shared shader cache.",
     [](StartupOptions& opt, const std::string&, const char* value) { opt.gfx.shader_cache = value; opt.gfx.shader_cache_shared = true; return kParseNext; })
MU_CLI(All, "--widescreen", Flag, kNone, "  Alias for --aspect 16:9.", APPLY(opt.gfx.aspect = gx::AspectMode::Wide16_9))
MU_CLI(TexturePacks, "--custom-textures", Flag, kNone, "  Load custom textures.", APPLY(opt.gfx.custom_textures = true))
MU_CLI(All, "--border", Value, kPath, " <file>  Use border artwork (sharp:<file> disables its soft edge).",
     [](StartupOptions& opt, const std::string&, const char* value) {
       opt.gfx.border_art = value; if (opt.gfx.border_art.rfind("sharp:", 0) == 0) { opt.gfx.border_edge = 0; opt.gfx.border_art.erase(0, 6); }
       return kParseNext;
     })
MU_CLI(All, "--ssaa", Value, kNone, " <1..4>  Set supersampling.", APPLY(opt.gfx.ssaa = std::clamp(std::atoi(value), 1, 4)))
MU_CLI(All, "--msaa", Value, kNone, " <1|2|4|8>  Set multisampling.",
     [](StartupOptions& opt, const std::string&, const char* value) { const int n = std::atoi(value); opt.gfx.msaa = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1; return kParseNext; })
MU_CLI(All, "--anisotropy", Value, kNone, " <1..16>  Set texture anisotropy.",
     APPLY(opt.gfx.anisotropy = std::clamp(std::atoi(value), 1, 16)))
MU_CLI(All, "--settings-window", Flag, kNone, "  Open the standalone Settings window.", accept,
     [](StartupOptions& opt, const char*) { opt.settings_window_only = true; })
MU_CLI(All, "--settings-interface", Value, kNoDialogs | kSettingsInterface, " <describe|apply> --settings-path <file>  Read or edit settings as JSON.", accept)
MU_CLI(All, "--settings-path", ValueBeforeSettings, kPath | kPrewarmAccepts | kPluginCliReads | kSettingsInterface | kMacPath, " <file>  Use this settings file and the profiles beside it.",
     APPLY(opt.gfx.settings_path = value),
     [](StartupOptions& opt, const char* value) { opt.gfx.settings_path = value; })
MU_CLI(All, "--settings-tab", ValueBeforeSettings, kNone, " <video|audio|game|controls|overlays|gecko>  Choose the Settings page.", accept,
     [](StartupOptions&, const char* value) {
       // Pages 5 (Customize) and 7 (Mods) were removed. Keep the current page numbers.
       static constexpr struct { const char* name; int page; } tabs[] = {
         {"video", 0}, {"audio", 1}, {"game", 2}, {"controls", 3}, {"overlays", 4}, {"gecko", 6}};
       for (const auto& tab : tabs)
         if (std::string_view(value) == tab.name) gx::settings_set_initial_tab(tab.page);
     })
MU_CLI(All, "--settings-standby", ValueBeforeSettings, kNone, " <parent PID>  Start Settings hidden for the given parent process.", accept,
     [](StartupOptions& opt, const char* value) { opt.settings_standby = std::strtoul(value, nullptr, 10); })
MU_CLI(All, "--settings-game-parent", ValueBeforeSettings, kNone, "", accept,
     [](StartupOptions& opt, const char* value) { opt.settings_game_parent = std::strtoul(value, nullptr, 10); })
MU_CLI(All, "--load-settings", Flag, kPrewarmAccepts, "  Load the settings file in a hidden run.", accept,
     [](StartupOptions& opt, const char*) { opt.load_settings = true; })
MU_CLI(All, "--pc-settings", Flag, kNone, "  Enable on-screen readouts, controller display and the Practice menu in a hidden run.",
     APPLY(opt.gfx.pc_settings = true))
MU_CLI(All, "--no-dialogs", Flag, kNoDialogs | kSettingsInterface, "  Log errors and write crash reports without opening message boxes.", accept, prepare_no_dialogs)
MU_CLI(All, "--no-crash-dialog", Flag, kNoDialogs, "  Alias for --no-dialogs.", accept, prepare_no_dialogs)
MU_CLI(All, "--volume", Value, kPrewarmAccepts, " <0..100>  Set the game audio volume.", APPLY(host::options.volume = std::atoi(value)))
MU_CLI(All, "--music", Value, kPrewarmAccepts, " <0..100>  Set the music volume.",
     APPLY(slippi::jukebox::set_user_volume(std::clamp(std::atoi(value), 0, 100))))
MU_CLI(All, "--no-music", Flag, kPrewarmAccepts, "  Mute the music.", APPLY(slippi::jukebox::set_user_volume(0)))
MU_CLI(All, "--music-volume", Value, kNone, " <0..100>  Set the music slider for a scripted run.",
     APPLY(slippi::jukebox::set_user_volume(std::atoi(value))))
MU_CLI(All, "--audio-dump", Value, kPath, " <file.wav>  Write the audio mix.", APPLY(host::options.audio_dump = value))
MU_CLI(All, "--list-audio-devices", Flag, kNone, "  Print audio endpoint IDs and names and exit.",
     [](StartupOptions&, const std::string&, const char*) {
       for (const auto& d : host::audio_list_devices()) std::printf("%s\t%s\n", d.id.c_str(), d.name.c_str());
       return 0;
     })
MU_CLI(All, "--sys-dir", Value, kPath | kPrewarmAccepts | kMacPath, " <folder>  Use this system data folder.",
     APPLY(host::options.sys_dir = value))
MU_CLI(All, "--no-remember-iso", Flag, kNone, "  Keep the standalone disc selection.", APPLY(opt.remember_iso = false))
MU_CLI(All, "--sysgen-data-dir", Value, kPath | kPrewarmAccepts | kMacPath, " <folder>  Use this writable generated data folder.",
     APPLY(opt.sysgen_data_dir = value))
MU_CLI(All, "--replay-dir", Value, kPath | kPrewarmAccepts | kMacPath, " <folder>  Use this default replay output folder.",
     APPLY(host::options.replay_dir = value))
MU_CLI(All, "--replay-month-folders", Flag, kPrewarmAccepts | kSettingsInterface, "  Default to saving replays in YYYY-MM subfolders, as Slippi does.",
     APPLY(host::options.replay_month_folders = true))
MU_CLI(All, "--compress-replays", Flag, kNone, "  Convert earlier .slp replays in the replay folder to .slpz.",
     APPLY(g_compress_replays = true))
MU_CLI(All, "--replay", Value, kPath | kMacPath, " <file.slp>  Play a replay.",
     [](StartupOptions& opt, const std::string&, const char* value) { opt.replay_requested = true; opt.replay_arg = playable_replay(value); return kParseNext; })
MU_CLI(All, "--replay-speed", Value, kNone, " <0.1..1>  Start replay playback at this speed (default 1).",
     apply_replay_speed)
MU_CLI(All, "--replay-start", Value, kNone, " <frame>  Seek unseen to this inclusive Slippi frame.",
     apply_replay_bound)
MU_CLI(All, "--replay-end", Value, kNone, " <frame>  Exit after showing this inclusive Slippi frame.",
     apply_replay_bound)
MU_CLI(All, "--record-video", Value, kPath | kNoDialogs, " <folder>  Write scheduled replay images and frames.json (Vulkan or D3D12).",
     APPLY(opt.record_video = value), prepare_hidden)
MU_CLI(All, "--record-fps", Value, kNone, " <positive integer>  Output video FPS metadata.",
     APPLY(opt.record_fps = value))
MU_CLI(All, "--record-schedule", Value, kPath, " <file>  One decimal Slippi replay time per output frame.",
     APPLY(opt.record_schedule = value))
MU_CLI(All, "--record-size", Value, kNone, " <WxH>  Output image size, default 960x720.",
     APPLY(opt.record_size = value))
MU_CLI(All, "-i", Value, kPath, " <file>  Read the replay path from a Dolphin playback communication file.",
     [](StartupOptions& opt, const std::string&, const char* value) { opt.replay_requested = true; opt.replay_arg = playable_replay(comm_file_replay(value)); return kParseNext; })
MU_CLI(All, "-b", Flag, kNone, "  Accept Dolphin's exit-at-end switch. Replays already exit at the end.", accept)
MU_CLI(All, "--trace", Value, kPath, " <file.trace>  Read a replay's session trace.", APPLY(replay_control::set_trace_file(value)))
MU_CLI(All, "--as-experienced", Flag, kNone, "  Look up the session trace beside the replay.",
     APPLY(replay_control::set_as_experienced(true)))
MU_CLI(All, "--card-dir", Value, kPath | kPrewarmAccepts | kMacPath, " <folder>  Store memory cards in this folder.",
     APPLY(host::options.card_dir = value))
MU_CLI(All, "--card-self-test", Value, kNoDialogs | kPath, " <new scratch folder>  Run the memory card self-test and exit.",
     APPLY(opt.card_self_test_dir = value))
MU_CLI(All, "--fighters-dir", Value, kPath | kPluginCliReads, " <absolute folder|none>  Choose the installed-fighter and plugin folder (overrides MELEE_FIGHTER_PLUGINS).",
     [](StartupOptions&, const std::string&, const char* value) {
       const std::string v = value;
       if (v != "none" && !std::filesystem::u8path(v).is_absolute()) {
         std::fprintf(stderr, "--fighters-dir needs an absolute folder path, or none for no installed fighters\n");
         return 2;
       }
       host::options.fighters_dir = v;
       host::options.fighters_dir_set = true;
       return kParseNext;
     })
MU_CLI(All, "--vanilla-only", Flag, kPrewarmAccepts | kPluginCliReads, "  Require retail 1.02 and suspend gameplay mods.", accept,
     [](StartupOptions&, const char*) { host::gameplay::vanilla_only_session = true; })
MU_CLI(All, "--vanilla-game", Flag, kPluginCliReads, "  Run without gameplay mods or installed fighters.",
     APPLY(host::options.vanilla_game = true))
MU_CLI(All, "--import-cosmetic", Value, kNoDialogs | kPath, " <file>  Import a costume into the catalog and exit.",
     APPLY(opt.cosmetic_import = value))
MU_CLI(All, "--select-cosmetic", Value, kNoDialogs, " <id>  Select a catalog asset and exit.", APPLY(opt.cosmetic_select = value))
MU_CLI(All, "--deselect-cosmetic", Value, kNoDialogs, " <slot>  Deselect that cosmetic slot and exit.",
     [](StartupOptions& opt, const std::string&, const char* value) { opt.cosmetic_deselect = value; opt.cosmetic_deselect_requested = true; return kParseNext; })
MU_CLI(All, "--enable-project-effects", Flag, kNoDialogs, "  Enable project effects and exit.",
     APPLY(opt.cosmetic_enable_effects = true))
MU_CLI(All, "--restore-vanilla-cosmetics", Flag, kNoDialogs, "  Restore original cosmetics and exit.",
     APPLY(opt.cosmetic_restore = true))
MU_CLI(All, "--cosmetic-status", Flag, kNoDialogs, "  Print the cosmetic profile and exit.", APPLY(opt.cosmetic_status = true))
MU_CLI(All, "--check-effect", Value, kNoDialogs | kPath, " <mod.dat|mod.zip|folder>  Judge one effect mod against --iso's disc and the catalog of\n"
     "    --settings-path, print one JSON line (works, works_after_restart, not_an_effect, broken) and exit:\n"
     "    0 works, 1 refused, 2 not checked.",
     APPLY(opt.effect_check = value))
MU_CLI(All, "--check-effects", Value, kNoDialogs | kPath, " <folder>  Judge every effect mod in a folder the same way, a JSON line each, and exit.",
     APPLY(opt.effects_check = value))
MU_CLI(All, "--csv", Value, kPath, " <out.csv>  With --check-effects, also write a CSV row per mod.", APPLY(opt.effects_csv = value))
MU_CLI(All, "--pal-stock-icons", Flag, kNone, "  Use PAL stock icons.", APPLY(enable_pal_stock_icons()))
MU_CLI(All, "--language", Value, kNone, " <game|japanese|english>  Choose the game language.",
     [](StartupOptions&, const std::string&, const char* value) {
       const std::string text = value;
       host::g_game_language.store(text == "japanese" ? 1 : text == "english" ? 2 : 0);
       return kParseNext;
     })
MU_CLI(All, "--no-screen-shake", Flag, kNone, "  Disable screen shake.", APPLY(disable_screen_shake()))
MU_CLI(All, "--gecko-codes", Value, kPath | kConflictsVanilla, " <file>  Load this file's enabled Gecko codes.",
     APPLY(load_startup_gecko_codes(value)))
MU_CLI(All, "--cpu-training", Value, kNone, " <hex>  Override the CPU training option word.",
     APPLY(gx::RenderOptions::live_cpu_training() = (uint32_t)std::strtoul(value, nullptr, 16)))
MU_CLI(All, "--auto-lcancel", Flag, kNone, "  Automatically L-cancel.", APPLY(lcancel::set_automatic(true)))
MU_CLI(All, "--lcancel-indicator", Flag, kNone, "  Show the L-cancel indicator.", APPLY(lcancel::set_indicator(true)))
MU_CLI(All, "--lcancel-log", Value, kPath, " <file.csv>  Log the fighters' action states and L-cancel timers.",
     APPLY(lcancel::set_log_path(value)))
MU_CLI(All, "--allow-matchmaking", Flag, kTestOnly, "  Allow matchmaking in an automated run.", APPLY(opt.allow_matchmaking = true))
MU_CLI(All, "--input-delay", Value, kNone, " <1..9>  Set input delay in every mode.", apply_input_delay)
MU_CLI(All, "--online-delay", Value, kNone, " <1..9>  Alias for --input-delay.", apply_input_delay)
MU_CLI(All, "--offline-delay", Value, kNone, " <1..9>  Alias for --input-delay.", apply_input_delay)
MU_CLI(All, "--resume", OptionalValue, kNone, " [online]  Resume at the Online menu.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       if (std::string_view(value) == "online") { opt.resume_online = true; source_port::set_resume_online(); }
       else host::log("resume: unknown value ignored"); // one bounded line, no untrusted argv text
       return kParseNext;
     })
MU_CLI(All, "--user-dir", Value, kPath | kPrewarmAccepts | kMacPath, " <folder>  Use this Slippi user folder.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       if (*value || !host::test_env::agent_copy()) opt.sysgen_user_dir = value;
       slippi::online::config().user_dir = opt.sysgen_user_dir;
       return kParseNext;
     })
MU_CLI(All, "--lobby-direct", Value, kNone, " <NAME#123>  Play one Slippi Direct match and exit.",
     [](StartupOptions&, const std::string&, const char* value) {
       std::string code = value;
       const auto hash = code.find('#');
       bool valid = hash > 0 && hash < code.size() - 1 && code.size() <= 18;
       for (size_t i = 0; i < code.size(); ++i)
         if (i != hash && !((code[i] >= '0' && code[i] <= '9') || (i < hash && code[i] >= 'A' && code[i] <= 'Z'))) valid = false;
       if (!valid) { std::fprintf(stderr, "Invalid lobby Direct code\n"); return 2; }
       slippi::online::config().lobby_code = code;
       return kParseNext;
     })
MU_CLI(All, "--lobby-character", Value, kNone, " <0..255>  Choose the character for --lobby-direct.",
     [](StartupOptions&, const std::string&, const char* value) {
       const std::string text = value; char* end = nullptr;
       long character = std::strtol(text.c_str(), &end, 10);
       if (text.empty() || *end || character < 0 || character > 255) { std::fprintf(stderr, "Invalid lobby character\n"); return 2; }
       slippi::online::config().lobby_character = (int)character;
       return kParseNext;
     })
MU_CLI(All, "--chat", Value, kNone, " <on|direct|off>  Set the quick chat policy.",
     [](StartupOptions&, const std::string&, const char* value) { std::string v = value; slippi::online::config().chat_settings.set_chat(v == "off" ? 2 : v == "direct" ? 1 : 0); return kParseNext; })
MU_CLI(All, "--netplay-port", Value, kNone, " <port>  Force the local Slippi port.",
     APPLY(slippi::Matchmaking::forced_port = (uint16_t)std::atoi(value)))
MU_CLI(All, "--local-peer", Value, kTestOnly, " <idx:port:ip:port[,ip:port,...]>  Connect directly to 1-3 test peers in player-index order.",
     [](StartupOptions&, const std::string&, const char* value) {
       // idx:local_port:ip:port[,ip:port[,ip:port]]: 2-4 instances peer directly without the
       // matchmaking server. The remotes are every other player in player-index order.
       std::string v = value; auto& lp = slippi::Matchmaking::local_peer;
       size_t a1 = v.find(':'), a2 = a1 == std::string::npos ? a1 : v.find(':', a1 + 1);
       bool ok = a1 != std::string::npos && a2 != std::string::npos;
       lp.remotes.clear();
       if (ok) {
         lp.local_index = std::atoi(v.substr(0, a1).c_str()); lp.local_port = (uint16_t)std::atoi(v.substr(a1 + 1, a2 - a1 - 1).c_str());
         for (size_t at = a2 + 1; ok && at <= v.size();) {
           size_t comma = v.find(',', at);
           std::string r = v.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
           size_t c = r.find(':');
           ok = c != std::string::npos && c > 0 && std::atoi(r.substr(c + 1).c_str()) > 0;
           lp.remotes.push_back(r);
           if (comma == std::string::npos) break;
           at = comma + 1;
         }
       }
       ok = ok && lp.local_port > 0 && !lp.remotes.empty() && lp.remotes.size() <= 3 && lp.local_index >= 0 && lp.local_index <= (int)lp.remotes.size();
       if (!ok) { std::fprintf(stderr, "--local-peer idx:port:ip:port[,ip:port[,ip:port]] (2-4 players, idx < players)\n"); return 2; }
       lp.enabled = true;
       return kParseNext;
     })
MU_CLI(All, "--test-stage", Value, kTestOnly, " <id>  Force the stage for a --local-peer test.",
     [](StartupOptions&, const std::string&, const char* value) {
       auto& lp = slippi::Matchmaking::local_peer;
       const int stage = std::atoi(value);
       if (stage < 0 || stage > 0xFFFF) { std::fprintf(stderr, "--test-stage requires a legal Slippi stage id\n"); return 2; }
       lp.test_stage = stage;
       return kParseNext;
     })
MU_CLI(All, "--record-native", Flag, kNone, "  Save offline replays even if disabled in settings.", APPLY(opt.gfx.replay_offline = true))
MU_CLI(All, "--slippi-menus", Value, kNone, " <on|off>  Select Slippi or retail menus.",
     [](StartupOptions&, const std::string&, const char* value) {
       const std::string v = value;
       if (v != "on" && v != "off") { std::fprintf(stderr, "--slippi-menus on|off\n"); return 2; }
       source_port::set_slippi_menus(v == "on");
       return kParseNext;
     })
MU_CLI(All, "--online-test", Value, kTestOnly, " <mode[:character[:color]]>  Start a test match with --local-peer.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       opt.online_test_arg = true;
       if (!source_port::set_online_test(value)) {
         std::fprintf(stderr, "%s", kOnlineTestUsage);
         return 2;
       }
       return kParseNext;
     })
MU_CLI(Squad, "--squad-test-invalid-lineup", Flag, kTestOnly, "  Use an invalid lineup in a Squad Strike test match.",
     APPLY(opt.squad_test_invalid_lineup = true))
MU_CLI(All, "--p2p-port", Value, kNone, " <local UDP port>  Set the local port for a peer-to-peer match.", apply_p2p)
MU_CLI(All, "--p2p-peer", Value, kNone, " <ip:port>  Add a peer address. Repeat to add candidates.", apply_p2p)
MU_CLI(All, "--p2p-slot", Value, kNone, " <0|1>  Select the local player slot.", apply_p2p)
MU_CLI(All, "--p2p-chars", Value, kNone, " <id[/color]:id[/color]>  Choose fighters for slots 0 and 1.", apply_p2p)
MU_CLI(All, "--p2p-stage", Value, kNone, " <stage id>  Choose the stage.", apply_p2p)
MU_CLI(All, "--p2p-seed", Value, kNone, " <hex>  Set the shared RNG seed.", apply_p2p)
MU_CLI(All, "--p2p-delay", Value, kNone, " <1..15>  Set input delay in frames.", apply_p2p)
MU_CLI(All, "--p2p-identity", Value, kPath | kMacPath, " <file>  Use this local identity.", apply_p2p)
MU_CLI(All, "--p2p-expect", Value, kNone, " <64 hex digits>  Require this peer identity key.", apply_p2p)
MU_CLI(All, "--p2p-result", Value, kPath | kMacPath, " <file>  Write the session result.", apply_p2p)
MU_CLI(All, "--p2p-names", Value, kNone, " <name:name>  Set the names for slots 0 and 1.", apply_p2p)
MU_CLI(All, "--p2p-connect-seconds", Value, kNone, " <1..600>  Set the connection timeout.", apply_p2p)
MU_CLI(All, "--p2p-games", Value, kNone, " <count>  Set the number of games (0 means no limit).", apply_p2p)
MU_CLI(All, "--script", Value, kPath | kMacPath, " <file>  Read scripted controller input.",
     [](StartupOptions& opt, const std::string&, const char* value) {
       if (!host::input_load_script(value)) {
         std::fprintf(stderr, "cannot load input script\n");
         return 1;
       }
       opt.scripted = true;
       return kParseNext;
     }, [](StartupOptions&, const char*) { host::test_env::automated = true; })
MU_CLI(All, "--match", Value, kNone, " <stage>:<p1>[:<p2>...]  Force match selections. A player takes kind[/c<level>][/x<costume>].",
     [](StartupOptions&, const std::string&, const char* value) {
       if (!source_port::set_match(value)) {
         std::fprintf(stderr, "--match <stage>:<p1>[:<p2>...], each player <kind>[/c<level>][/x<costume>]\n");
         return 2;
       }
       return kParseNext;
     })
MU_CLI(All, "--boot-match", Flag, kTestOnly, "  Start offline VS with --match and --script. Script frame 0 is the first VS frame.",
     APPLY(opt.boot_match = true))
MU_CLI(All, "--time-base", Value, kNone, " <ticks>  Set a fixed time base for tests.",
     APPLY(host::options.time_base = std::strtoull(value, nullptr, 0)))
MU_CLI(All, "--rng-seed", Value, kNone, " <seed>  Set the RNG seed at the first VS frame.",
     [](StartupOptions&, const std::string&, const char* value) { host::options.rng_seed = (uint32_t)std::strtoul(value, nullptr, 0); host::options.rng_seed_set = true; return kParseNext; })
MU_CLI(All, "--state-trace", Value, kPath | kMacPath, " <file>  Write a simulation state trace.",
     accept)
MU_CLI(All, "--state-digest", Value, kPath | kMacPath, " <file>  Write a per-frame state digest.",
     APPLY(host::options.state_digest = value))
MU_CLI(All, "--input-log", Value, kPath, " <file>  Log controller input.", APPLY(host::options.input_log = value))
MU_CLI(All, "--trace-calls", Flag, kNone, "  Trace calls into the host.", APPLY(host::options.trace_calls = true))
MU_CLI(All, "--quiet", Flag, kPrewarmAccepts, "  Reduce log output.", APPLY(host::options.quiet = true))
MU_CLI(All, "--log-file", ValueBeforeSettings, kPath | kPrewarmAccepts | kMacPath, " <file>  Write logs to this path.",
     APPLY(host::options.log_file = value),
     // Loading settings can open the log. Set its path before the first log line.
     [](StartupOptions&, const char* value) { host::options.log_file = value; })
MU_CLI(All, "--profile", Flag, kNone, "  Profile simulation.", APPLY(sim_profiler::request(false)))
MU_CLI(All, "--profile-render", Flag, kNone, "  Profile simulation and rendering.", APPLY(sim_profiler::request(true)))
MU_CLI(All, "--lag-test", Flag, kConflictsVanilla, "  Enable the adapter lag test.", accept,
     [](StartupOptions&, const char*) { _putenv_s("MELEE_LAG_TEST", "1"); })
