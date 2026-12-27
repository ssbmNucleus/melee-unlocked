// MoltenVK as this program loads it binds without Metal argument buffers (gx_vulkan.h). Its limits show which way
// it binds: Metal takes 128 textures in a stage without argument buffers, and MoltenVK reports 256 with them.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_vulkan.h"
#include <cstdio>
#include <dlfcn.h>
#include <vulkan/vulkan.h>

int main(int argc, char** argv) {
  gx::moltenvk_library();
  void* library = argc == 2 ? dlopen(argv[1], RTLD_NOW | RTLD_LOCAL) : nullptr;
  if (!library) { std::printf("FAIL: cannot load MoltenVK: %s\n", argc == 2 ? dlerror() : "no path"); return 1; }
  const auto create = (PFN_vkCreateInstance)dlsym(library, "vkCreateInstance");
  const auto devices = (PFN_vkEnumeratePhysicalDevices)dlsym(library, "vkEnumeratePhysicalDevices");
  const auto properties = (PFN_vkGetPhysicalDeviceProperties)dlsym(library, "vkGetPhysicalDeviceProperties");
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  VkInstance instance;
  if (create(&info, nullptr, &instance) != VK_SUCCESS) { std::printf("FAIL: no Vulkan instance\n"); return 1; }
  uint32_t count = 1;
  VkPhysicalDevice device;
  if (devices(instance, &count, &device) < 0 || !count) { std::printf("FAIL: no Vulkan device\n"); return 1; }
  VkPhysicalDeviceProperties found;
  properties(device, &found);
  const uint32_t textures = found.limits.maxPerStageDescriptorSampledImages;
  std::printf("%s: %s: %u textures in a stage\n", textures <= 128 ? "PASS" : "FAIL", found.deviceName, textures);
  return textures <= 128 ? 0 : 1;
}
