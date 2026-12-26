add_test(NAME source_vulkan_cold_start COMMAND "${Python3_EXECUTABLE}" -B
  "${PROJECT_SOURCE_DIR}/port/tests/vulkan_cold_start_test.py" "$<TARGET_FILE:melee_source>")
set_tests_properties(source_vulkan_cold_start PROPERTIES LABELS game TIMEOUT 300 SKIP_RETURN_CODE 77)
add_test(NAME source_vulkan_recovery COMMAND "${Python3_EXECUTABLE}" -B
  "${PROJECT_SOURCE_DIR}/port/tests/vulkan_recovery_test.py" "$<TARGET_FILE:melee_source>")
set_tests_properties(source_vulkan_recovery PROPERTIES LABELS game TIMEOUT 210 SKIP_RETURN_CODE 77)
