// Android-only native log bridge: mirrors stdout/stderr to logcat and to the
// file named by SHIFT_LOG_FILE (<files>/logs/game.log), and records fatal
// signals so the launcher can show the last game log after a crash.
#pragma once

namespace carview {

void start_android_log_bridge();
void android_log_line(const char* line);

}  // namespace carview
