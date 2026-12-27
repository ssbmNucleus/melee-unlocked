// The settings list shared by the desktop window and the launcher.
// Plain rows use their INI key as the ID. Composite rows declare all backing keys.
// SPDX-License-Identifier: GPL-2.0-or-later

Registry make_registry(Platform platform) {
  Registry r(platform);
  auto& quality = r.choice("quality", "Quality", "Resolution matched to your window, 4x filtering, your monitor's refresh rate with smooth in-between frames.",
           {"Low", "Medium", "High", "Ultra", "Custom"}, Codec::Quality)
      .keys({"scale", "ssaa", "anisotropy", "fps", "subframe"});
  quality.info["choices"][4]["read_only"] = true;
  r.choice("fps", "Frame rate", "Match monitor follows your display's refresh rate. With G-Sync or FreeSync, it caps the frame rate just below that rate.", {})
      .options({{-1, "Match monitor"}, {0, "Unlocked"}, {60, "60"}, {120, "120"}, {144, "144"}, {165, "165"},
                {200, "200"}, {240, "240"}, {360, "360"}, {480, "480"}})
      .info["custom_range"] = {{"min", 30}, {"max", 2000}};
  r.toggle("vsync", "VSync (prevents tearing)", "On prevents tearing but can add display latency. Off favors lower latency. When G-Sync or FreeSync is detected, presentation stays tear-free.", Codec::Vsync)
      .keys({"vsync", "vsyncchoice"});
  r.choice("fullscreen", "Display", "Press F11 or Alt+Enter in the game window to toggle fullscreen.",
           {"Window", "Borderless fullscreen", "Exclusive fullscreen (experimental)"}, Codec::Display)
      .keys({"fullscreen", "exclusivefullscreen"});
  r.choice("aspect_ratio", "Aspect ratio", "Wider shapes widen matches and keep menus at 4:3. Fill follows the window size.",
           {"Native (73:60)", "4:3", "16:9", "16:10", "Fill my screen", "Custom"});
  r.number("truewscustomw", "Custom shape (W:H) — Width", "Wider than 64:27 is drawn with side bars.", 1, 100, "", Kind::Number)
      .when("aspect_ratio", {static_cast<int>(AspectMode::Custom)});
  r.number("truewscustomh", "Custom shape (W:H) — Height", "Custom ratios are drawn at a minimum of 4:3.", 1, 100, "", Kind::Number)
      .when("aspect_ratio", {static_cast<int>(AspectMode::Custom)});
  r.choice("window", "Window size", "Choose a fixed window size or resize the game window freely.", {})
      .options({{"follow", "Follow window"}, {"640x480", "640x480 (4:3)"}, {"960x720", "960x720 (4:3)"},
                {"1280x960", "1280x960 (4:3)"}, {"1440x1080", "1440x1080 (4:3)"},
                {"1600x1200", "1600x1200 (4:3)"}, {"1920x1440", "1920x1440 (4:3)"},
                {"1280x720", "1280x720 (16:9)"}, {"1920x1080", "1920x1080 (16:9)"}, {"2560x1440", "2560x1440 (16:9)"}})
      .next().enabled("fullscreen", {0}, "Fullscreen uses the whole screen.")
      .info["custom_size"] = {{"min_width", 320}, {"min_height", 240}};

  r.group = "Image quality";
  r.choice("scale", "Internal resolution", "Auto matches the resolution to the window.",
           {"Auto", "Native (640x528)", "2x (1280x1056) for 720p", "3x (1920x1584) for 1080p",
            "4x (2560x2112) for 1440p", "5x (3200x2640)", "6x (3840x3168) for 4K", "7x (4480x3696)", "8x (5120x4224)"});
  r.choice("antialiasing", "Anti-aliasing", "MSAA smooths polygon edges only and costs little.",
           {"None", "2x MSAA (light)", "4x MSAA", "8x MSAA", "4x SSAA (supersampling)", "9x SSAA (heavier)", "16x SSAA (heaviest)"}, Codec::Antialiasing)
      .keys({"msaa", "ssaa"});
  r.choice("anisotropy", "Anisotropic filtering", "Texture anisotropic filtering.", {})
      .options({{1, "1x"}, {2, "2x"}, {4, "4x"}, {8, "8x"}, {16, "16x"}});
  r.action("vram_usage", "Video memory in use");

  r.toggle("arcade_look", "Arcade look",
           "Adds a grid backdrop and 2D camera. Offline matches and replays also show attack and projectile hitboxes and a combo counter.");
  auto& crt = r.choice("crt_filter", "CRT look", "Makes the game look like it is on a tube TV: a flat studio monitor, or a home television with curved glass.",
                       {"Off", "Studio monitor", "Home television"});
  if (platform != Platform::Windows) crt.enabled("backend", {"vulkan"}, "The CRT look needs the Vulkan graphics backend.");

  r.group = "Graphics";
  auto& backend = r.choice("backend", "Graphics backend", "Takes effect at the next launch: save settings, then restart.", {}).next();
  if (platform == Platform::Windows)
    backend.options({{"vulkan", "Vulkan (default)"}, {"d3d12", "Direct3D 12"}, {"d3d11", "Direct3D 11 (older GPUs and drivers)"}});
  else
    backend.options({{"vulkan", "Vulkan (default)"}, {"d3d12", "OpenGL"}});

  r.group = "Borders";
  r.add("borderart", "Border art", "Choose a picture or looping MP4 from Borders. Use 4:3 in a wide window to see the side bars.", Kind::Path)
      .info.update(Json{{"folder", "Borders"}, {"empty_label", "None (black bars)"}, {"extensions", {".png", ".jpg", ".jpeg", ".bmp", ".mp4"}}});
  r.choice("borderedge", "Border edge", "Soft shadow: the game picture casts a gradient shadow on the art beside it.", {"Sharp", "Soft shadow"})
      .nonempty("borderart");
  r.action("open_borders_folder", "Open Borders folder");
  r.group = "Character select";
  r.toggle("videobackgrounds", "Character select video", "Play VideoBackgrounds/css.mp4 behind character select. The video loops without sound.");
  r.action("open_video_backgrounds", "Open VideoBackgrounds folder");
  r.group = "Picture";
  r.choice("subframe", "Sub-frame animation", "Samples supported animation beyond the latest pose. Sudden stops can require correction.",
           {"Off (60 Hz poses only)", "Predict ahead (no delay, can overshoot on speed changes)", "Interpolate (exact, one frame of delay)"});

#if MU_TEXTURE_PACKS
  r.group = "HUD and texture packs";
  r.toggle("customtextures", "Use texture packs", "Texture packs can replace the HUD, menu art, and stage textures.");
  r.toggle("prefetchtextures", "Load them at startup", "Decodes every replacement once when the game starts instead of the first time each texture appears.").next();
  r.action("open_texture_packs", "+ Add");
#endif
  r.group = "Advanced";
  r.toggle("latencytest", "Display latency test",
           "For photodiode testers. X + D-pad Down switches the picture between black and white. X + D-pad Up restores it.");
  r.toggle("lagtestnext", "Lossless adapter lag test (next launch only)",
           "Restart with the adapter in Slippi lag test mode. The game boots to character select and uses a separate memory card. The following launch is normal.")
      .next();
  r.action("lag_test_status", "Lag test status");

  r.tab = "Audio";
  r.group = "Volume";
  r.number("music", "Music", "Music volume.", 0, 100, "%");
  r.toggle("music_muted", "Mute music", "Silences music while keeping its saved volume.");
#if MU_MUSIC_PACKS
  r.toggle("musicpacks", "Use custom music", "Re-enter the stage to play the replacement. Vanilla audio mode uses disc music.");
  r.action("open_music_packs", "Open music packs");
#endif
  r.number("volume", "Volume", "Game audio volume.", 0, 100, "%");
  r.group = "Output";
  if (platform == Platform::Windows)
    r.choice("audio_mode", "Audio mode", "Auto and Low latency share the Windows output with other apps.",
             {"Auto: Windows shared (recommended)", "Low latency: Windows shared", "WASAPI exclusive", "ASIO\xC2\xAE (audio interface)"}).next();
  else
    r.choice("audio_mode", "Audio mode", "Auto uses a larger buffer. Low latency uses shorter audio periods.",
             {"Auto (recommended)", "Low latency (adjustable buffer)", "Low latency (fixed buffer)"}, Codec::SdlAudioMode).next();
  r.choice("audio_device", "Output device", "Used by the shared and exclusive audio modes, and by Auto if ASIO cannot start.", {})
      .options({{"", platform == Platform::Windows ? "Windows default" : "System default"}})
      .enabled("audio_mode", {0, 1, 2}, "ASIO uses its own driver.").next().info["device_choices"] = true;
  r.choice("audio_asio_driver", "ASIO driver", "ASIO uses outputs 1 and 2 of your interface. If it cannot start, the game uses Windows shared audio.", {})
      .options({{"", "Default ASIO driver"}}).windows().when("audio_mode", {3}).next().info["device_choices"] = true;
  r.choice("audio_asio_buffer", "ASIO buffer", "Smaller is less delay; too small can crackle. Driver default uses the size set in the interface's control panel.", {})
      .options({{0, "Driver default"}, {64, "64 samples"}, {96, "96 samples"}, {128, "128 samples"},
                {192, "192 samples"}, {256, "256 samples"}, {384, "384 samples"}, {512, "512 samples"}})
      .windows().next().when("audio_mode", {3}).info["custom_range"] = {{"min", 32}, {"max", 2048}, {"step", 1}};
  r.number("audio_buffer_ms", "Audio buffer", "Less buffering reduces delay; too little can cause gaps.", 5, 120, "ms")
      .when("audio_mode", {1});
  r.action("audio_latency", "Output latency");
  r.action("audio_output_gaps", "Output gaps this session");
  r.group = "Sound effects";
  if (kShowFasterSoundEffects)
    r.toggle("audio_early_keyon", "Faster sound effects", "Starts sound effects up to one sound frame (5 ms) sooner, offline only. Online matches and replays use console timing. Music is unaffected.");
  r.toggle("mute_voices", "Mute character voices", "The fighters' voices are silent: shouts, grunts, taunts and KO screams.");

  r.tab = "Game";
  r.group = "Input";
  r.toggle("backgroundinput", "Background input", "On: controllers keep playing while another window is in front.");
  r.group = "Language";
  r.choice("gamelanguage", "Game language", "The game's own choice follows that option. Applies as each screen loads.",
           {"The game's own choice", "Japanese", "English"});
  r.group = "Game";
  r.toggle("unlock_all", "Unlock everything", "On: every fighter, stage and mode is available from the start.");
  r.toggle("zelda_as_sheik", "Zelda starts as Sheik", "When you pick Zelda, the match starts as Sheik, as holding A at the start does in Versus.");
  r.toggle("results_screen", "Show results screen", "On: the results screen after each offline match.");

  r.group = "Shield colors";
  const char* shield_ids[] = {"shield_colorp1", "shield_colorp2", "shield_colorp3", "shield_colorp4", "shield_color_online"};
  const char* shield_labels[] = {"P1 shield", "P2 shield", "P3 shield", "P4 shield", "Online (you)"};
  for (size_t i = 0; i < std::size(shield_ids); ++i) {
    auto& row = r.add(shield_ids[i], shield_labels[i], "Your shield and KO blast colors.", Kind::Color);
    row.info["nullable"] = true;
    row.info["empty_label"] = i == 4 ? "P1 color" : "Port color";
    if (i == 4) row.info["port_color"] = "PORT";
    auto& choices = row.info["choices"] = Json::array();
    if (i == 4) choices.push_back({{"value", "PORT"}, {"label", "Port color"}});
    for (int j = 0; j < kShieldColorCount; ++j) {
      const auto* c = kShieldColorRgb[j];
      char color[8]{};
      std::snprintf(color, sizeof color, "#%02X%02X%02X", unsigned(c[0]), unsigned(c[1]), unsigned(c[2]));
      choices.push_back({{"value", color}, {"label", kShieldColorNames[j]}});
    }
  }
  r.group = "Input delay";
  r.choice("onlinedelay", "Input delay", "Applies in offline VS, Training, 1P, and from the next online match. Higher delay can reduce online rollbacks.",
           {"1 frame", "2 frames", "3 frames", "4 frames", "5 frames", "6 frames", "7 frames", "8 frames", "9 frames"},
           Codec::Plain, 1);
  r.group = "Online";
  r.toggle("early_inputs3", "Early inputs", "Sends your presses and stick moves the moment they happen, between frames, so the other player's game guesses them right more often and rolls back less.");
  r.choice("quickchat", "Quick chat", "Applies from the next match.", {"On", "Direct matches only", "Off"});
  r.toggle("directpause", "Pause in Direct Connect", "Applies the next time you connect. Either player can turn off pausing for both.");
  r.choice("portcolour1", "Port color, first choice", "Online 1v1: you show in your first choice (your tag and damage display).",
           {"Any", "Red", "Blue", "Yellow", "Green"}, Codec::Plain, -1);
  r.choice("portcolour2", "Port color, second choice", "Applies from your next connection.",
           {"Any", "Red", "Blue", "Yellow", "Green"}, Codec::Plain, -1);
  const char* blocked_keys[] = {"blockcode1", "blockcode2", "blockcode3"};
  for (const char* key : blocked_keys) {
    auto& row = r.add(key, "Skip in Unranked", "Up to three connect codes you do not want to play in Unranked.", Kind::Text);
    row.info["max_bytes"] = 16;
    row.info["uppercase"] = true;
    row.info["placeholder"] = "CODE#123";
  }
  r.toggle("online_return_training", "After an online session ends, go back to Training mode",
           "When the other player leaves, you hold Z to leave, or the connection drops after a match, the game goes to Training mode's character select instead of staying online.");
  r.toggle("slippi_spectator", "Spectator server (Slippi Launcher broadcast, overlays, experimental)",
           "Sends this game to the Slippi Launcher on this PC the way Slippi Dolphin does.").next();
  r.number("slippi_spectator_port", "Port", "51441 is Slippi Dolphin's port, the one the Slippi Launcher looks at.",
           1, 65535, "", Kind::Number).next();
  r.action("spectator_status", "Spectator server status");
  r.group = "Replays";
  r.add("replay_folder", "Replay folder",
        "Where your replays are saved, on this computer. Default: the folder the game was started with. "
        "If this folder cannot be used, the replay is saved in the default folder and the game says so.", Kind::Path)
      .next().info.update(Json{{"picker", "folder"}, {"empty_label", "Default replay folder"}});
  r.toggle("replay_month_folders", "Month folders",
           "Puts each replay in a folder for its month, such as 2026-11, inside the replay folder, as Slippi does. "
           "Default: as the game was started, which follows the Slippi Launcher's monthly folders.").next();
  r.toggle("replay_offline", "Save offline replays",
           "Save local VS and Training matches in your replay folder. Online matches always save.").next();
  if (product::kDiscordAppId[0]) {
    r.group = "Discord";
    r.toggle("discordon", "Discord presence (show what you are playing; friends can press Join)", "Who can see or join depends on your Discord activity privacy settings.");
  }
  r.group = "Stages";
  r.toggle("freeze_fd", "Freeze Final Destination", "Final Destination's background stays on its first form: no transformations and no white flash.");
  r.toggle("stadium_frozen", "Freeze Pokemon Stadium (offline only)", "Pokemon Stadium stays on its base form all match, never transforming.");
  r.group = "CPU players";
  r.toggle("cpu_20xx", "20XX CPUs", "CPUs play with the 20XX Hack Pack's AI. Offline matches only.");
  r.choice("cpu_tech", "CPU tech", "How a CPU techs when it lands in tumble. Offline only.", {"Off", "In place", "Roll forward", "Roll back", "Miss", "Random"});
  r.choice("cpu_getup", "CPU getup", "What a CPU does from the floor after a missed tech. Offline only.", {"Off", "Stand", "Roll forward", "Roll back", "Getup attack", "Random"});
  r.choice("cpu_di", "CPU DI", "Which way a CPU holds the stick when it is launched. Offline only.", {"Off", "None", "Random", "Survival"});
  r.choice("cpu_sdi", "CPU smash DI", "Which way a CPU shifts during hitlag. Offline only.", {"Off", "None", "Random", "With the hit", "Against the hit", "Up", "Down"});
  r.toggle("cpu_notaunt", "CPUs never taunt", "CPUs never start a taunt. Offline only.");
  r.toggle("cpu_lcancel", "CPUs always L-cancel", "Every CPU aerial landing is L-canceled. Offline only.");
  r.toggle("cpu_nojab", "CPU Falcon: no rapid jab", "A CPU Captain Falcon never starts his rapid jab. Offline only.");
  r.toggle("cpu_notransform", "CPU Zelda and Sheik: no transform", "A CPU Zelda or Sheik never uses the down special. Offline only.");
  r.action("reset_cpu_training", "Reset CPU training options");
  r.group = "Stage effects";
  r.toggle("fodreflections", "Fountain of Dreams reflections", "On: keep Fountain of Dreams' water reflection and particles.");
  r.toggle("cssbackgroundfree", "Character select background plays through", "On: the character select background plays its whole animation instead of starting over every few seconds.");

  r.group = "L-cancel";
  const char* built_in = "Slippi's codes, built in";
  r.choice("lcancel_flash_mode", "L-cancel flash", "Flash red on a miss, green on success, or both.", {})
      .options({{0, "Off"}, {1, "Missed (red)"}, {5, "Success (green)"}, {6, "Both (red / green)"}})
      .keys({"lcancel_flash_mode", "lcancelindicator"}).alternate(built_in);
  r.toggle("autolcancel", "Auto L-cancel", "Works offline. In Direct, both players must enable it in Options.");
  r.group = "HUD";
  r.number("stockhudscale", "Stock icon size", "Display only; updates during play. Larger values may overlap in four-player matches.", 75, 175, "%");
  r.number("damagehudscale", "Damage number size", "Display only; updates during play. Larger values may overlap in four-player matches.", 75, 175, "%");
  r.toggle("palstockicons", "PAL style stock icons", "Smaller stock icons, set a little higher, as in the PAL version.");
  r.toggle("playertags", "Always show player tags", "The P1, P2, P3 and P4 markers over the fighters stay up for the whole match.");
  r.toggle("noscreenshake", "Disable screen shake", "The camera no longer shakes on hard hits, explosions and stage effects.").alternate(built_in);
  r.number("screenshake", "Screen shake strength", "How strongly the camera shakes on hard hits, explosions and stage effects.", 0, 200, "%")
      .when("noscreenshake", {false});
  r.toggle("hide_ko_explosions", "Hide KO explosions", "No burst of color when a fighter is KO'd off the side, top or bottom.");
  r.choice("hide_percents", "Damage percents", "Without emblems keeps the damage numbers. Hidden removes the numbers and emblems.",
           {"Shown", "Without emblems", "Hidden"}, Codec::Percents).keys({"hide_percents", "hide_hud_emblems"});
  r.toggle("hide_match_hud", "Hide match HUD", "Hide the timer, damage and stocks on your screen.");

  r.group = "Community codes";
  struct Code { const char* id; uint32_t bit; const char* label; const char* help; };
  const Code codes[] = {
    {"hud_fade", MU_DISPLAY_OPTION_HUD_FADE, "HUD transparency", "A player's damage and stock icons turn see-through while a fighter is behind them."},
    {"nana_percent", MU_DISPLAY_OPTION_NANA_PERCENT, "Show Nana's percent", "Nana's damage under each Ice Climbers player's percent."},
    {"ally_indicators", MU_DISPLAY_OPTION_ALLY_INDICATORS, "Ally indicators online", "Online: YOU over your fighter, and a heart over your teammate in teams."},
    {"angel_stock_colors", MU_DISPLAY_OPTION_ANGEL_STOCK_COLORS, "Respawn platform by stocks", "The respawn platform turns green with three stocks left, orange with two, red with one."},
    {"no_go_text", MU_DISPLAY_OPTION_NO_GO_TEXT, "Hide GO! at match start", "No GO! graphic when a match starts. Its sound and timing are unchanged."},
    {"vcancel_sound", MU_DISPLAY_OPTION_VCANCEL_SOUND, "V-cancel sound", "The menu's confirm sound plays on a successful V-cancel."},
    {"no_fighter_shadows", MU_DISPLAY_OPTION_NO_FIGHTER_SHADOWS, "Hide fighter shadows", "Fighters cast no shadow on the stage (the No Character Shadows code)."},
    {"center_2p_hud", MU_DISPLAY_OPTION_CENTER_2P_HUD, "Center the HUD for two players", "With only players 1 and 2 in a match, their percents sit in the middle of the screen (the Center Align 2P HUD code)."},
    {"hitbox_id_colors", MU_DISPLAY_OPTION_HITBOX_ID_COLORS, "Hitbox colors by ID", "Shown hitboxes: ID 0 red, 1 green, 2 cyan, 3 purple."},
    {"hitbox_id_order", MU_DISPLAY_OPTION_HITBOX_ID_ORDER, "Highest-priority hitbox on top", "Shown hitboxes are drawn 3 to 0, so ID 0 is in front."},
    {"hitbox_angles", MU_DISPLAY_OPTION_HITBOX_ANGLES, "Hitbox knockback angles", "Shown hitboxes carry a line along their knockback angle."},
    {"hq_fod_reflections", MU_DISPLAY_OPTION_HQ_FOD_REFLECTIONS, "Full Fountain of Dreams reflections", "With Fountain of Dreams reflections on: the reflection at full resolution with full fighter models and live background scenery."},
    {"instant_melee", MU_DISPLAY_OPTION_INSTANT_MELEE, "Instant Melee", "Faster stage, stage select and character select loads, and pausing during the match countdown."},
    {"free_pause_camera", MU_DISPLAY_OPTION_FREE_PAUSE_CAMERA, "Unrestricted pause camera", "The pause camera turns all the way down, left and right and zooms much further."},
    {"boot_to_css", MU_DISPLAY_OPTION_BOOT_TO_CSS, "Boot to character select", "The game starts at the character select, past the title screen and menus (the Boot to CSS code)."},
  };
  for (const auto& code : codes) r.bit(code.id, "community_codes", code.bit, code.label, code.help);
  r.rows.back().next();

  r.tab = "Controls";
  r.group = "Controllers";
  r.toggle("rumble2", "Rumble (controller vibration)",
           "GameCube controllers on an adapter and Xbox controllers can vibrate. The game's Options > Rumble also applies to each port.");
  r.toggle("swpro_gc_picture", "Use GameCube layout for Switch bindings",
           "Choose a GameCube button on the diagram, then press the Switch button to bind to it.");
  r.number("stick_modifier_percent", "Stick modifier push",
           "While the stick modifier is held, buttons mapped to stick directions push by this percentage.", 10, 100, "%");
  r.action("controller_devices", "Controller devices");
  r.action("controller_routing", "Controller port assignments");
  r.action("controller_bindings", "Controller bindings");
  r.action("controller_capture", "Button and axis capture");
  r.action("controller_options", "Rumble, stick and trigger settings");
  r.action("controller_profiles", "Controller profiles");
  r.action("import_dolphin_profile", "Import from Dolphin");
  r.action("reset_gamecube_adapter", "Reset GameCube adapter");
  r.action("phobgcc", "PhobGCC");
  r.action("controller_test", "Controller test");

  r.tab = "Overlays";
  r.group = "Game and replays";
  r.toggle("clean_replays", "Clean replays", "While a replay plays, nothing is drawn over the game.");
  r.toggle("playernicknames", "Show player nicknames above fighters", "Shows each online player's name at Melee's player-tag anchor. Local display only.");
  r.toggle("training_hud", "Show Training mode's HUD", "Off: Training mode's Speed, Enemy and damage panels are not drawn, for sparring with nothing on screen.");
  r.toggle("matchmakinghint", "Show the Practice menu hint in Training", "Start + D-pad Up + Z opens the Practice menu. The hint stops by itself once you have used it.");
  auto& style = r.choice("practicestyle", "Practice menu look", "How the Practice menu (Start + D-pad Up + Z in Training) looks.", {});
  for (int i = 0; i < practice_menu::kStyleCount; ++i)
    style.info["choices"].push_back({{"value", i}, {"label", practice_menu::style_name(i)}});
  r.group = "Performance";
  r.toggle("performance", "Performance overlay", "Shows the performance graph.");
  r.toggle("showfps", "FPS counter (top left)", "Shows the frame rate.");
  r.choice("showping", "Ping while online (under the FPS)", "Shows ping under the FPS counter.", {"Off", "Once a second", "Live"}, Codec::Ping)
      .keys({"showping", "liveping"});
  r.toggle("netoverlay", "Network and timing", "Online only: the last 10 seconds as you got them.");
  r.group = "Controller overlay";
  r.toggle("inputoverlay", "Controller overlay", "An on-screen controller for streams. Use Move or resize controller overlay to place it.");
  r.toggle("inputoverlayvalues", "Show values", "Each stick's position as the game reads it. A full press is 1.0000.")
      .enabled("inputoverlay", {true}, "Turn on the controller overlay first.");
  r.number("inputoverlaystick", "Stick size", "The size of the sticks shown in the overlay.", 1, 10)
      .enabled("inputoverlay", {true}, "Turn on the controller overlay first.");
  const char* ports[] = {"P1", "P2", "P3", "P4"};
  for (int i = 0; i < 4; ++i) {
    r.bit(("inputoverlayports.p" + std::to_string(i + 1)).c_str(), "inputoverlayports", 1u << i, ports[i], "Show this port in the controller overlay.");
    r.rows.back().enabled("inputoverlay", {true}, "Turn on the controller overlay first.");
  }
  r.toggle("inputoverlayhideborder", "Hide background", "Removes the panel behind the overlay, leaving only the buttons and sticks.")
      .enabled("inputoverlay", {true}, "Turn on the controller overlay first.");
  r.action("position_controller_overlay", "Move or resize controller overlay");
  r.tab = "Gecko Codes";
  r.group = built_in;
  r.register_group();
  return r;
}
