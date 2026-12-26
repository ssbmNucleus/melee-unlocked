add_executable(port_menu_mods_test tests/menu_mods_test.cpp app/source_guest_boundary.cpp)
target_link_libraries(port_menu_mods_test PRIVATE runtime)
target_include_directories(port_menu_mods_test PRIVATE runtime/abi)
target_compile_options(port_menu_mods_test PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/EHsc;/utf-8>")
target_compile_definitions(port_menu_mods_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
mu_built_test(port_menu_mods port_menu_mods_test)
set_tests_properties(port_menu_mods PROPERTIES TIMEOUT 60)
if(NOT NUCLEUS_PUBLIC_BUILD)
  add_test(NAME source_menu_parts_direct COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/menu_parts_direct_test.py"
    "$<TARGET_FILE:melee_source>" "$<TARGET_FILE:port_menu_mods_test>")
  set_tests_properties(source_menu_parts_direct PROPERTIES LABELS game TIMEOUT 310 SKIP_RETURN_CODE 77)
endif()
