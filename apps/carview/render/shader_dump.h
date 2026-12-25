#pragma once

namespace carview {

// Debug-only switch for release builds. When SHIFT_SHADER_DUMP=1, every SPIR-V
// module passed to vkCreateShaderModule is written to SHIFT_SHADER_DUMP_DIR
// (or <settings dir>/shader_dumps). Off by default; never enable for release.
void install_shader_dump_hook();

}  // namespace carview
