#pragma once

#include <linux/capability.h>

namespace pipewire_client {
  struct api_t {
    long (*read)(__user_cap_header_struct *, __user_cap_data_struct *);
    void (*init)();
  };
  extern const api_t system_api;

  // Recheck the running process on each client open, including after a portal or KWin setup.
  bool initialize(const api_t &api = system_api);

  template<class Native, class Pulse>
  auto open_microphone(bool has_socket, Native native, Pulse pulse, const api_t &api = system_api) {
    if (has_socket && initialize(api)) {
      if (auto microphone = native()) return microphone;
    }
    return pulse();
  }
}  // namespace pipewire_client
