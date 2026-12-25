#include "render/shader_dump.h"

#include <volk.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace carview {

namespace {

using CreateShaderModuleFn = PFN_vkCreateShaderModule;

CreateShaderModuleFn g_real_create_shader_module = nullptr;
std::atomic<uint32_t> g_shader_dump_seq{0};

std::filesystem::path shader_dump_dir() {
  if (const char* dir = std::getenv("SHIFT_SHADER_DUMP_DIR"); dir && *dir) return std::filesystem::path(dir);
  if (const char* settings = std::getenv("SHIFT_SETTINGS"); settings && *settings) {
    return std::filesystem::path(settings).parent_path() / "shader_dumps";
  }
  return std::filesystem::path("shader_dumps");
}

VKAPI_ATTR VkResult VKAPI_CALL dump_create_shader_module(VkDevice device, const VkShaderModuleCreateInfo* info,
                                                         const VkAllocationCallbacks* alloc,
                                                         VkShaderModule* module) {
  try {
    if (info && info->pCode && info->codeSize >= 4u) {
      const std::filesystem::path dir = shader_dump_dir();
      std::error_code ec;
      std::filesystem::create_directories(dir, ec);
      const uint32_t seq = g_shader_dump_seq.fetch_add(1u, std::memory_order_relaxed);
      char name[48];
      std::snprintf(name, sizeof name, "shader_%05u.spv", seq);
      std::ofstream out(dir / name, std::ios::binary | std::ios::trunc);
      if (out) {
        out.write(reinterpret_cast<const char*>(info->pCode), std::streamsize(info->codeSize));
      }
    }
  } catch (...) {
    // Debug dump must never break shader module creation.
  }
  return g_real_create_shader_module(device, info, alloc, module);
}

}  // namespace

void install_shader_dump_hook() {
  const char* on = std::getenv("SHIFT_SHADER_DUMP");
  if (!on || !*on || *on == '0') return;
  if (g_real_create_shader_module || !vkCreateShaderModule) return;
  g_real_create_shader_module = vkCreateShaderModule;
  vkCreateShaderModule = &dump_create_shader_module;
  std::fprintf(stderr, "[shader-dump] debug SPIR-V dump enabled (dir=%s)\n", shader_dump_dir().string().c_str());
}

}  // namespace carview
