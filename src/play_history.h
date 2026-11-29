#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace play_history {
  struct device_t {
    std::string name;
    std::int64_t milliseconds = 0;
  };

  struct game_t {
    std::int64_t milliseconds = 0;
    std::int64_t last_streamed = 0;  // Unix seconds, for display only.
    std::map<std::string, device_t> devices;
  };
  using games_t = std::map<std::string, game_t>;
  using generation_t = std::uint64_t;
  using clock = std::chrono::steady_clock;

  class journal_t {
  public:
    explicit journal_t(std::filesystem::path file, std::chrono::seconds checkpoint_interval = {});
    void start(generation_t generation, std::string game, std::string device, std::string name,
               clock::time_point now = clock::now());
    bool retire(generation_t generation, clock::time_point now = clock::now());
    bool flush();
    void finish(generation_t generation, clock::time_point now = clock::now());
    std::optional<games_t> snapshot(clock::time_point now = clock::now());
    bool clear(const std::string &game, clock::time_point now = clock::now());
    bool forget(const std::string &game, clock::time_point now = clock::now());

  private:
    struct stream_t {
      std::string game;
      std::string device;
      std::string name;
    };
    void account(clock::time_point now);
    bool save(const std::string &game, bool forget, clock::time_point now);
    void checkpoint_loop(std::stop_token stop);
    std::filesystem::path file_;
    std::mutex mutex_;  // Session transitions and uncommitted intervals only.
    std::mutex file_mutex_;  // Serialize journal reads, writes and resets.
    std::map<generation_t, stream_t> streams_;
    games_t pending_;
    std::int64_t accounted_to_ = 0;
    std::chrono::seconds checkpoint_interval_;
    std::condition_variable_any changed_;
    std::jthread writer_;
  };

  journal_t &host();
}
