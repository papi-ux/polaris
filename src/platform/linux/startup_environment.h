#pragma once

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <linux/capability.h>
#include <string_view>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace platf::startup {
  enum class mode { unknown, desktop, capture_helper };

  inline mode initial_mode = mode::unknown;
  inline const char *setup_account = nullptr;
  inline char fixed_path[] = "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";

  inline mode detect_mode() {
    errno = 0;
    if (getauxval(AT_SECURE)) return mode::capture_helper;
    if (errno) return mode::unknown;
    __user_cap_header_struct header {_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct caps[_LINUX_CAPABILITY_U32S_3] {};
    if (syscall(SYS_capget, &header, caps) != 0) return mode::unknown;
    return caps[CAP_TO_INDEX(CAP_SYS_ADMIN)].permitted & CAP_TO_MASK(CAP_SYS_ADMIN) ?
             mode::capture_helper : mode::desktop;
  }

  inline bool keep(std::string_view entry) {
    const auto separator = entry.find('=');
    if (separator == entry.npos) return false;
    const auto name = entry.substr(0, separator);
    constexpr std::string_view names[] {
      "DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XDG_SESSION_ID", "XDG_SESSION_TYPE",
      "XDG_SESSION_DESKTOP", "XDG_CURRENT_DESKTOP", "DBUS_SESSION_BUS_ADDRESS", "XAUTHORITY",
      "HOME", "USER", "LOGNAME", "LANG", "LANGUAGE", "POLARIS_GAMESCOPE_COMPOSITE_CURSOR",
      "POLARIS_PORTAL_DBUS_ADDRESS", "POLARIS_PORTAL_DMABUF", "POLARIS_PYROWAVE_GPU_INPUT", "POLARIS_SERVICE_RESTART",
      "POLARIS_STREAM_SINK",
    };
    for (const auto allowed : names) {
      if (allowed == name) return true;
    }
    return name.starts_with("LC_") && name.size() > 3;
  }

  inline bool valid(char *const env[]) {
    bool has_path = false;
    for (; *env; ++env) {
      if (std::strcmp(*env, fixed_path) == 0 && !has_path) {
        has_path = true;
      } else if (!keep(*env)) {
        return false;
      }
    }
    return has_path;
  }

  inline void report(bool passed) {
    const std::string_view line = passed ? "Startup environment check: passed\n" : "Startup environment check: failed\n";
    ssize_t written;
    do {
      written = write(STDERR_FILENO, line.data(), line.size());
    } while (written < 0 && errno == EINTR);
    if (!passed || written != static_cast<ssize_t>(line.size())) _exit(EXIT_FAILURE);
  }

  inline void prepare(mode detected, char *argv[], char *env[]) {
    initial_mode = detected;
    if (detected == mode::unknown) _exit(EXIT_FAILURE);
    if (detected == mode::desktop) return;

    // Operate on the loader's vector. libc and DSO constructors also receive this address.
    char **next = env;
    char **end = env;
    for (; *end; ++end) {
      if (keep(*end)) {
        *next++ = *end;
      } else if (!setup_account && getuid() == 0 && geteuid() == 0 && std::strncmp(*end, "SUDO_USER=", 10) == 0) {
        // sudo -H host setup needs the original account, even after removing the variable.
        setup_account = *end + 10;
      }
    }
    if (next == end) {
      // An empty or already minimal vector with no PATH has no spare pointer slot.
      // Supply a larger vector to exec. On this next entry PATH supplies the spare slot.
      const auto count = static_cast<size_t>(end - env);
      auto **expanded = static_cast<char **>(calloc(count + 2, sizeof(char *)));
      if (expanded) {
        std::memcpy(expanded, env, count * sizeof(char *));
        expanded[count] = fixed_path;
        execve("/proc/self/exe", argv, expanded);
      }
      report(false);
    }
    *next++ = fixed_path;
    *next = nullptr;
    report(valid(env));
  }

  inline void preinit(int, char *argv[], char *env[]) {
    prepare(detect_mode(), argv, env);
  }

  inline void enter_main() {
    const auto current = detect_mode();
    if (current != initial_mode || current == mode::unknown) {
      if (current == mode::capture_helper && initial_mode != mode::capture_helper) report(false);
      _exit(EXIT_FAILURE);
    }
  }

  inline bool allows_tray() {
    return initial_mode != mode::capture_helper;
  }

  inline int init_tray(int (*initialize)()) {
    return allows_tray() ? initialize() : 0;
  }
}  // namespace platf::startup
