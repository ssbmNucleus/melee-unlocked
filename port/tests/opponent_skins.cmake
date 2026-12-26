# Opponents' skins online (host/costume_served_form.h, host/skin_fetch.h, host/opponent_skins.h,
# hle/mu_skin_wire.h): unit tests, and the corpus tool (not a test: it needs the retail disc and a
# folder of skins, tools/skin_corpus.py drives it).
# Included from port/CMakeLists.txt; paths are relative to port/.

add_executable(port_costume_served_form_test tests/costume_served_form_test.cpp)
if(WIN32)
  target_sources(port_costume_served_form_test PRIVATE runtime/host/costume_served_form.cpp)
  target_link_libraries(port_costume_served_form_test PRIVATE port_cosmetic_test_objects)
endif()
target_include_directories(port_costume_served_form_test PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_costume_served_form_test PRIVATE cxx_std_17)
target_compile_options(port_costume_served_form_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc>")
target_compile_definitions(port_costume_served_form_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_costume_served_form_test PRIVATE "$<$<PLATFORM_ID:Windows>:bcrypt;comdlg32;user32>")
add_test(NAME port_costume_served_form COMMAND port_costume_served_form_test)

if(WIN32)
add_executable(port_skin_corpus tests/skin_corpus.cpp runtime/host/costume_served_form.cpp)
target_include_directories(port_skin_corpus PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_skin_corpus PRIVATE cxx_std_17)
target_compile_options(port_skin_corpus PRIVATE /EHsc)
target_compile_definitions(port_skin_corpus PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_skin_corpus PRIVATE port_cosmetic_test_objects bcrypt comdlg32 user32)
endif()

# Fetch by id and hash through the mod browser's real GET (http_client.h), against a stand-in API the test
# serves itself on 127.0.0.1 (ports 42050-42089).
add_executable(port_skin_fetch_test tests/skin_fetch_test.cpp)
if(WIN32)
  target_sources(port_skin_fetch_test PRIVATE runtime/host/skin_fetch.cpp runtime/host/mod_browser.cpp
    runtime/host/roster.cpp)
  target_link_libraries(port_skin_fetch_test PRIVATE port_cosmetic_test_objects)
endif()
target_include_directories(port_skin_fetch_test PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_skin_fetch_test PRIVATE cxx_std_17)
target_compile_options(port_skin_fetch_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc>")
target_compile_definitions(port_skin_fetch_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(port_skin_fetch_test PRIVATE "$<$<PLATFORM_ID:Windows>:winhttp;ws2_32;bcrypt;comdlg32;user32>")
add_test(NAME port_skin_fetch COMMAND port_skin_fetch_test)
set_tests_properties(port_skin_fetch PROPERTIES SKIP_RETURN_CODE 77)   # a public build: no stand-in
# The view marker on the card's own download route, the 400 retry and installs: a process of its own,
# so its API requests do not pass the mod browser's 30 a minute with the cases above.
add_test(NAME port_skin_fetch_view COMMAND port_skin_fetch_test --view)
set_tests_properties(port_skin_fetch_view PROPERTIES SKIP_RETURN_CODE 77)   # a public build: no stand-in
# The site's listing: an opponent's skin is taken only when the site lists the hash the opponent sent
# (none listed, another listed, the listing unreadable: refused). Its own process, as --view.
add_test(NAME port_skin_fetch_listing COMMAND port_skin_fetch_test --listing)
set_tests_properties(port_skin_fetch_listing PROPERTIES SKIP_RETURN_CODE 77)   # a public build: no stand-in
# What an install from the Mods menu accepts (mod_browser::install_file, install_export), against the
# same stand-in: the validation rules for a card's download.
add_test(NAME port_card_install COMMAND port_skin_fetch_test --install)
set_tests_properties(port_card_install PROPERTIES SKIP_RETURN_CODE 77)   # a public build: no stand-in
# A skin's voice from the site (docs/voice-mods.md): the sound bank in a card's export at install, and
# an opponent's fetch of the bank its wearer announced. Its own process, as --view.
add_test(NAME port_skin_voice COMMAND port_skin_fetch_test --voice)
set_tests_properties(port_skin_voice PROPERTIES SKIP_RETURN_CODE 77)   # a public build: no stand-in

# The receiving machine's Teams color (host/opponent_skins.h costume_of_slot, recolor_form): an
# opponent's skin fetched for the color picked, served in the color played. Synthetic files, no disc.
add_executable(port_opponent_skins_recolor_test tests/opponent_skins_recolor_test.cpp app/source_guest_boundary.cpp)
target_link_libraries(port_opponent_skins_recolor_test PRIVATE runtime)
target_include_directories(port_opponent_skins_recolor_test PRIVATE runtime/host runtime/hle)
target_compile_options(port_opponent_skins_recolor_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc;/utf-8>")
target_compile_definitions(port_opponent_skins_recolor_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
mu_built_test(port_opponent_skins_recolor port_opponent_skins_recolor_test)

# A two-file fighter's costume (the Ice Climbers; Zelda and Sheik) installed and removed through the Mods
# menu's own paths, against the test's own stand-in site: both files, one recorded costume, one row.
add_executable(port_climbers_install_test tests/climbers_install_test.cpp app/source_guest_boundary.cpp)
target_link_libraries(port_climbers_install_test PRIVATE runtime "$<$<PLATFORM_ID:Windows>:ws2_32>")
target_include_directories(port_climbers_install_test PRIVATE runtime/host runtime/hle)
target_compile_options(port_climbers_install_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc;/utf-8>")
target_compile_definitions(port_climbers_install_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
mu_built_test(port_climbers_install port_climbers_install_test)
# The mod browser's pictures against the same stand-in: offline, 503 and 429 leave the stand empty and no
# missing-picture marker (Linux's HTTP layer reports them the same way).
mu_built_test(port_mod_browser_pictures port_climbers_install_test --pictures)
# A card the site lists a voice for, installed from the Mods menu: through the export, which holds the bank.
mu_built_test(port_mod_browser_voice port_climbers_install_test --voice)
if(WIN32)
  mu_built_test(port_project_costumes port_climbers_install_test --project-pair)
  set_tests_properties(port_project_costumes PROPERTIES LABELS game)
  mu_built_test(port_skin_read_retry port_climbers_install_test --read-retry)
  set_tests_properties(port_skin_read_retry PROPERTIES LABELS game)
  # An extra color (m-ex) in Teams, lock-in to the opponent's machine, on the disc's retail files: in
  # its Default slot only, on both machines; an extra-color Ice Climbers pair only when associated.
  mu_built_test(port_skin_extra_teams port_climbers_install_test --extra-teams)
  set_tests_properties(port_skin_extra_teams PROPERTIES LABELS game)
endif()

# The wire message (header-only).
add_executable(port_mu_skin_wire_test tests/mu_skin_wire_test.cpp)
target_include_directories(port_mu_skin_wire_test PRIVATE runtime/hle)
target_compile_features(port_mu_skin_wire_test PRIVATE cxx_std_17)
target_compile_options(port_mu_skin_wire_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc>")
add_test(NAME port_mu_skin_wire COMMAND port_mu_skin_wire_test)
