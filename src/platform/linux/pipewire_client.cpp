#include "pipewire_client.h"

#include <charconv>
#include <filesystem>
#include <mutex>
#include <sys/syscall.h>
#include <unistd.h>

#include <pipewire/pipewire.h>

#include "src/logging.h"

namespace pipewire_client {
  namespace {
    long read_caps(__user_cap_header_struct *header, __user_cap_data_struct *sets) {
      return syscall(SYS_capget, header, sets);
    }

    void init_library() {
      static std::once_flag init;
      std::call_once(init, [] { pw_init(nullptr, nullptr); });
    }

    bool all_threads_clear(const api_t &api) {
      const auto caller = gettid();
      bool saw_caller = false;
      std::error_code ec;
      for (std::filesystem::directory_iterator it {"/proc/self/task", ec}, end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        pid_t tid = 0;
        const auto last = name.data() + name.size();
        const auto parsed = std::from_chars(name.data(), last, tid);
        if (parsed.ec != std::errc {} || parsed.ptr != last || tid <= 0) return false;

        __user_cap_header_struct header {_LINUX_CAPABILITY_VERSION_3, tid};
        __user_cap_data_struct sets[_LINUX_CAPABILITY_U32S_3] {};
        if (api.read(&header, sets) != 0) return false;
        for (const auto &set : sets) {
          if (set.permitted != 0) return false;
        }
        saw_caller |= tid == caller;
      }
      return !ec && saw_caller;
    }
  }  // namespace

  constinit const api_t system_api {read_caps, init_library};

  bool initialize(const api_t &api) {
    if (!all_threads_clear(api)) {
      static std::once_flag notice;
      std::call_once(notice, [] {
        BOOST_LOG(info) << "Native PipeWire capture unavailable in this process. Audio uses PulseAudio.";
      });
      return false;
    }
    api.init();
    return true;
  }
}  // namespace pipewire_client
