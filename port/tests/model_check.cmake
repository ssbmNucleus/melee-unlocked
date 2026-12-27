# The structure check of costume and stage files (host/model_check.h): the corpus tool and the test
# with changed input. Included from port/CMakeLists.txt; paths are relative to port/.

# Verdicts and a census over folders of files (how the limits were sized against the retail disc).
if(WIN32)
add_executable(port_model_check_corpus tests/model_check_corpus.cpp runtime/host/model_check.cpp runtime/gx/gx_texture.cpp)
target_include_directories(port_model_check_corpus PRIVATE runtime/host)
target_compile_features(port_model_check_corpus PRIVATE cxx_std_17)
target_compile_options(port_model_check_corpus PRIVATE /EHsc /utf-8)
target_compile_definitions(port_model_check_corpus PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

# Changed input through the check, a second reading written from the game's loaders, and the host's
# later stages (the served forms). The quick run uses files made in the test and a fixed seed;
# port_model_check_fuzz_real adds every costume and stage file of the disc MELEE_TEST_ISO names.
# -DMU_TEST_ASAN=ON builds this program, and the host sources in it, with MSVC's address checks
# (/fsanitize=address). The effect patch receiver uses the same option.
option(MU_TEST_ASAN "Build port_model_check_fuzz_test with /fsanitize=address" OFF)
add_executable(port_model_check_fuzz_test tests/model_check_fuzz_test.cpp)
target_include_directories(port_model_check_fuzz_test PRIVATE runtime/host runtime/ppc runtime/hle runtime/gx third_party)
target_compile_features(port_model_check_fuzz_test PRIVATE cxx_std_17)
target_compile_definitions(port_model_check_fuzz_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(WIN32)
  target_sources(port_model_check_fuzz_test PRIVATE runtime/host/costume_served_form.cpp)
  target_compile_options(port_model_check_fuzz_test PRIVATE /EHsc /utf-8)
  target_link_libraries(port_model_check_fuzz_test PRIVATE bcrypt comdlg32 user32)
  if(MU_TEST_ASAN)
    target_sources(port_model_check_fuzz_test PRIVATE ${MU_COSMETIC_SOURCES}
      runtime/host/archive_unpack.cpp runtime/host/http_client.cpp)
    target_compile_options(port_model_check_fuzz_test PRIVATE /fsanitize=address /Zi)
    target_link_options(port_model_check_fuzz_test PRIVATE /INCREMENTAL:NO /DEBUG)
  else()
    target_link_libraries(port_model_check_fuzz_test PRIVATE port_cosmetic_test_objects)
  endif()
endif()
add_test(NAME port_model_check_fuzz COMMAND port_model_check_fuzz_test)
set_tests_properties(port_model_check_fuzz PROPERTIES TIMEOUT 120)
if(WIN32)
  add_test(NAME port_model_check_fuzz_real COMMAND port_model_check_fuzz_test --real --seconds 120)
  set_tests_properties(port_model_check_fuzz_real PROPERTIES SKIP_RETURN_CODE 77 LABELS slow TIMEOUT 600)
endif()
