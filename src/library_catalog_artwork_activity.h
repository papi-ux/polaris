#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace library_catalog::autofill {
  // Only generation and wakeup state are shared with producers. No provider work runs
  // on the thread that changes the library, permissions, key or artwork settings.
  struct activity {
    std::mutex mutex;
    std::condition_variable changed;
    uint64_t generation = 0;
    unsigned pending = 0;
    uint64_t credentials = 0;
  };

  inline activity &events() {
    static activity value;
    return value;
  }
  inline uint64_t credentials_generation() {
    auto &e = events();
    std::lock_guard lock(e.mutex);
    return e.credentials;
  }
  inline void credentials_changed() {
    auto &e = events();
    { std::lock_guard lock(e.mutex); ++e.credentials; ++e.generation; }
    e.changed.notify_all();
  }
  inline void notify() {
    auto &event = events();
    { std::lock_guard lock(event.mutex); ++event.generation; }
    event.changed.notify_all();
  }
}
