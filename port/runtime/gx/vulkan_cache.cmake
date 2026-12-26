# Both renderers' compiler variants consume the same generated HLSL and pipeline keys.
set(vk_shader_abi "")
foreach(source gx_shader.cpp gx_shader.h)
  set(input "${CMAKE_CURRENT_LIST_DIR}/${source}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
  file(READ "${input}" data)
  string(REPLACE "\r\n" "\n" data "${data}")
  string(SHA256 digest "${data}")
  string(APPEND vk_shader_abi "${digest}")
endforeach()
string(SHA256 vk_shader_abi "${vk_shader_abi}")
set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/gx_vulkan.cpp" APPEND PROPERTY
  COMPILE_DEFINITIONS "GX_VK_SHADER_ABI=\"${vk_shader_abi}\"")
