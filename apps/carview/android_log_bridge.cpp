#include "android_log_bridge.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef __ANDROID__
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>

namespace {

int g_shift_log_fd = -1;

void shift_log_line(const char* line) {
  if (!line) return;
  __android_log_print(ANDROID_LOG_INFO, "ShiftEngine", "%s", line);
  if (g_shift_log_fd >= 0) {
    const size_t n = std::strlen(line);
    ssize_t w = ::write(g_shift_log_fd, line, n);
    if (w >= 0) w = ::write(g_shift_log_fd, "\n", 1);
    (void)w;
  }
}

void shift_log_address(const char* tag, uintptr_t addr) {
  char buf[256];
  Dl_info dli{};
  if (addr != 0 && dladdr(reinterpret_cast<void*>(addr), &dli) && dli.dli_fname) {
    const auto off = static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(dli.dli_fbase));
    std::snprintf(buf, sizeof buf, "[crash] %s %s+0x%llx", tag, dli.dli_fname, off);
  } else {
    std::snprintf(buf, sizeof buf, "[crash] %s 0x%llx", tag, static_cast<unsigned long long>(addr));
  }
  shift_log_line(buf);
}

// Walks the crashing thread's register state (ucontext) and its frame-pointer
// chain. _Unwind_Backtrace starts inside this handler and cannot cross the
// signal frame on Android, so the interrupted PC/LR and saved frame pointers
// are the only usable stack.
void shift_log_crash_context(void* ucv) {
  auto* uc = static_cast<ucontext_t*>(ucv);
  if (!uc) return;
  const uintptr_t pc = uc->uc_mcontext.pc;
  const uintptr_t lr = uc->uc_mcontext.regs[30];
  const uintptr_t fp = uc->uc_mcontext.regs[29];
  const uintptr_t sp = uc->uc_mcontext.sp;
  shift_log_address("pc", pc);
  shift_log_address("lr", lr);
  shift_log_address("fp", fp);
  shift_log_address("sp", sp);
  uintptr_t frame = fp;
  for (int i = 0; i < 24 && frame != 0; ++i) {
    if ((frame & 7u) != 0 || frame < sp || frame - sp > (16u << 20)) break;
    const uintptr_t next_fp = *reinterpret_cast<const uintptr_t*>(frame);
    const uintptr_t ret = *reinterpret_cast<const uintptr_t*>(frame + 8);
    if (ret == 0) break;
    char tag[16];
    std::snprintf(tag, sizeof tag, "fp#%d", i);
    shift_log_address(tag, ret);
    if (next_fp <= frame) break;
    frame = next_fp;
  }
}

struct CrashUnwindState {
  void* frames[32];
  int count = 0;
};

_Unwind_Reason_Code crash_unwind_cb(_Unwind_Context* ctx, void* arg) {
  auto* state = static_cast<CrashUnwindState*>(arg);
  if (state->count >= 32) return _URC_END_OF_STACK;
  const uintptr_t ip = _Unwind_GetIP(ctx);
  if (ip != 0) state->frames[state->count++] = reinterpret_cast<void*>(ip);
  return _URC_NO_REASON;
}

void shift_crash_signal_handler(int sig, siginfo_t* info, void* ucv) {
  char buf[256];
  std::snprintf(buf, sizeof buf, "[crash] fatal signal %d at address %p", sig, info ? info->si_addr : nullptr);
  shift_log_line(buf);
  shift_log_crash_context(ucv);
  CrashUnwindState state;
  _Unwind_Backtrace(crash_unwind_cb, &state);
  for (int i = 0; i < state.count; ++i) {
    char tag[16];
    std::snprintf(tag, sizeof tag, "u#%d", i);
    shift_log_address(tag, reinterpret_cast<uintptr_t>(state.frames[i]));
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

void install_crash_logging() {
  struct sigaction sa {};
  sa.sa_sigaction = shift_crash_signal_handler;
  sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
  sigaction(SIGILL, &sa, nullptr);
  sigaction(SIGFPE, &sa, nullptr);
  sigaction(SIGABRT, &sa, nullptr);
}

void* android_log_bridge(void* arg) {
  int fd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  char buf[1024];
  std::string line;
  ssize_t n;
  while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
    line.append(buf, size_t(n));
    size_t pos;
    while ((pos = line.find('\n')) != std::string::npos) {
      std::string msg = line.substr(0, pos);
      if (!msg.empty() && msg.back() == '\r') msg.pop_back();
      if (!msg.empty()) shift_log_line(msg.c_str());
      line.erase(0, pos + 1);
    }
  }
  if (!line.empty()) shift_log_line(line.c_str());
  ::close(fd);
  return nullptr;
}

}  // namespace

namespace carview {

void android_log_line(const char* line) { shift_log_line(line); }

void start_android_log_bridge() {
  static bool started = false;
  if (started) return;
  started = true;
  if (const char* log_path = std::getenv("SHIFT_LOG_FILE"); log_path && *log_path) {
    g_shift_log_fd = ::open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  }
  install_crash_logging();
  int pfd[2];
  if (::pipe(pfd) == 0) {
    ::dup2(pfd[1], STDOUT_FILENO);
    ::dup2(pfd[1], STDERR_FILENO);
    ::close(pfd[1]);
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    pthread_t th;
    void* thread_arg = reinterpret_cast<void*>(static_cast<intptr_t>(pfd[0]));
    if (::pthread_create(&th, nullptr, android_log_bridge, thread_arg) == 0) ::pthread_detach(th);
  }
  shift_log_line("=== Shift Engine launch ===");
}

}  // namespace carview

#else

namespace carview {

void android_log_line(const char*) {}

void start_android_log_bridge() {}

}  // namespace carview

#endif
