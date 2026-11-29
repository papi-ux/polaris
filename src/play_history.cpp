#include "play_history.h"

#include <algorithm>
#include <ctime>
#include <limits>
#include <set>
#include <utility>

#include <nlohmann/json.hpp>

#include "logging.h"
#include "platform/common.h"
#include "private_state_file.h"

namespace play_history {
  NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(device_t, name, milliseconds)
  NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(game_t, milliseconds, last_streamed, devices)

  namespace {
    constexpr std::size_t max_file_bytes = 16 * 1024 * 1024;

    std::optional<games_t> decode(const private_state_file::read_result_t &read) {
      if (read.status == private_state_file::read_status_e::missing) return games_t {};
      if (!read) return std::nullopt;
      try {
        const auto doc = nlohmann::json::parse(read.payload);
        if (doc.at("version") != 1) return std::nullopt;
        auto games = doc.at("games").get<games_t>();
        for (const auto &[id, game] : games) {
          if (id.empty() || game.milliseconds < 0 || game.last_streamed < 0 || game.last_streamed > 8640000000000LL) return std::nullopt;
          for (const auto &[device, played] : game.devices) {
            if (device.empty() || played.milliseconds < 0 || played.milliseconds > game.milliseconds) return std::nullopt;
          }
        }
        return games;
      } catch (const nlohmann::json::exception &) {
        // Keep an unreadable or newer journal intact.
      }
      return std::nullopt;
    }

    std::int64_t plus_time(std::int64_t left, std::int64_t right) {
      return left + std::min(right, std::numeric_limits<std::int64_t>::max() - left);
    }

    void add(games_t &saved, const games_t &pending) {
      for (const auto &[id, delta] : pending) {
        auto &game = saved[id];
        game.milliseconds = plus_time(game.milliseconds, delta.milliseconds);
        game.last_streamed = std::max(game.last_streamed, delta.last_streamed);
        for (const auto &[device_id, played] : delta.devices) {
          auto &device = game.devices[device_id];
          device.name = played.name;
          device.milliseconds = plus_time(device.milliseconds, played.milliseconds);
        }
      }
    }
  }

  journal_t::journal_t(std::filesystem::path file, std::chrono::seconds checkpoint_interval):
    file_(std::move(file)), checkpoint_interval_(checkpoint_interval) {}

  void journal_t::account(clock::time_point now) {
    const auto tick = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    if (tick <= accounted_to_) return;
    const auto elapsed = tick - accounted_to_;
    accounted_to_ = tick;
    // Two playing clients covering the same interval contribute once to the game total.
    std::set<std::string> games;
    std::set<std::pair<std::string, std::string>> devices;
    for (const auto &[generation, stream] : streams_) {
      auto &game = pending_[stream.game];
      if (games.insert(stream.game).second) {
        game.milliseconds += elapsed;
        game.last_streamed = std::time(nullptr);
      }
      if (devices.emplace(stream.game, stream.device).second) {
        auto &device = game.devices[stream.device];
        device.name = stream.name;
        device.milliseconds += elapsed;
      }
    }
  }

  void journal_t::start(generation_t generation, std::string game, std::string device, std::string name, clock::time_point now) {
    if (game.empty() || device.empty()) return;
    std::lock_guard lock(mutex_);
    account(now);
    streams_.try_emplace(generation, stream_t {std::move(game), std::move(device), std::move(name)});
    if (checkpoint_interval_.count() > 0 && !writer_.joinable()) {
      writer_ = std::jthread([this](std::stop_token stop) { checkpoint_loop(stop); });
    }
    changed_.notify_one();
  }

  void journal_t::checkpoint_loop(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (changed_.wait(lock, stop, [&] { return !streams_.empty() || !pending_.empty(); })) {
      changed_.wait_for(lock, stop, checkpoint_interval_, [] { return false; });
      if (stop.stop_requested()) return;
      account(clock::now());
      lock.unlock();
      flush();
      lock.lock();
    }
  }

  bool journal_t::save(const std::string &game_id, bool forget_game, clock::time_point now) {
    std::lock_guard file_lock(file_mutex_);
    games_t batch;
    {
      std::lock_guard lock(mutex_);
      if (!game_id.empty()) {
        account(now);
        if (forget_game) std::erase_if(streams_, [&](const auto &entry) { return entry.second.game == game_id; });
      }
      if (pending_.empty() && game_id.empty()) return true;
      batch.swap(pending_);
    }

    const auto result = private_state_file::update_atomic(file_, max_file_bytes, [&](const auto &read) -> std::optional<std::string> {
      auto saved = decode(read);
      if (!saved) return std::nullopt;
      add(*saved, batch);
      if (!game_id.empty()) saved->erase(game_id);
      return nlohmann::json {{"version", 1}, {"games", *saved}}.dump();
    });
    // A directory-sync error occurs after the new bytes are visible. Only retry uncommitted intervals.
    if (result.status == private_state_file::write_status_e::not_committed) {
      std::lock_guard lock(mutex_);
      add(batch, pending_);
      pending_.swap(batch);
    }
    if (!result) BOOST_LOG(warning) << "Play History could not be durably saved.";
    return static_cast<bool>(result);
  }

  bool journal_t::retire(generation_t generation, clock::time_point now) {
    std::lock_guard lock(mutex_);
    if (!streams_.contains(generation)) return false;
    account(now);
    streams_.erase(generation);
    return true;
  }

  bool journal_t::flush() {
    return save({}, false, {});
  }

  void journal_t::finish(generation_t generation, clock::time_point now) {
    if (retire(generation, now)) flush();
  }

  std::optional<games_t> journal_t::snapshot(clock::time_point now) {
    std::lock_guard file_lock(file_mutex_);
    games_t batch;
    {
      std::lock_guard lock(mutex_);
      account(now);
      batch = pending_;
    }
    auto saved = decode(private_state_file::read_secure(file_, max_file_bytes));
    if (saved) add(*saved, batch);
    return saved;
  }

  bool journal_t::clear(const std::string &game, clock::time_point now) {
    return !game.empty() && save(game, false, now);
  }

  bool journal_t::forget(const std::string &game, clock::time_point now) {
    return !game.empty() && save(game, true, now);
  }

  journal_t &host() {
    static journal_t journal(platf::appdata() / "play-history.json", std::chrono::minutes(1));
    return journal;
  }
}
