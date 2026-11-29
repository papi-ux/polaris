/**
 * @file src/emulator_install.h
 * @brief Reviewed user-scope mGBA installation from the stable Flathub application ref.
 *
 */
#pragma once

#include "emulator_library.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <sstream>
#include <stop_token>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace emulator_install {
  inline constexpr std::string_view flathub_remote = "flathub";
  inline constexpr std::string_view flathub_repo_url = "https://dl.flathub.org/repo/flathub.flatpakrepo";
  inline constexpr std::chrono::milliseconds remotes_timeout = std::chrono::seconds {30};
  inline constexpr std::chrono::milliseconds remote_add_timeout = std::chrono::minutes {2};
  /// Emulators with their runtimes are hundreds of megabytes; a slow link still finishes.
  inline constexpr std::chrono::milliseconds install_timeout = std::chrono::minutes {45};
  inline constexpr std::size_t maximum_message_bytes = 400;

  enum class state_e {
    installing,
    cancelling,
    cancelled,
    installed,
    failed,
  };

  inline std::string_view state_name(state_e state) {
    switch (state) {
      case state_e::installing:
        return "installing";
      case state_e::cancelling: return "cancelling";
      case state_e::cancelled: return "cancelled";
      case state_e::installed:
        return "installed";
      case state_e::failed:
        break;
    }
    return "failed";
  }

  struct job_t {
    state_e state = state_e::installing;
    std::string message;
    std::int64_t started_at = 0;  ///< epoch seconds
    std::int64_t finished_at = 0;  ///< epoch seconds, 0 while installing
    std::int64_t generation = 0;
  };

  struct run_result_t {
    int exit_status = 127;
    bool timed_out = false;
    std::string output;  ///< standard output and standard error, interleaved
  };

  /// Runs one program without a shell and waits for it, killing it at the timeout.
  using runner_t = std::function<run_result_t(const std::vector<std::string> &argv, std::chrono::milliseconds timeout, std::stop_token)>;

  inline std::vector<std::string> remotes_argv(const std::string &flatpak) {
    return {flatpak, "remotes", "--user", "--show-disabled", "--columns=name,url,options"};
  }

  inline std::vector<std::string> remote_add_argv(const std::string &flatpak) {
    return {flatpak, "remote-add", "--user", "--if-not-exists", std::string(flathub_remote), std::string(flathub_repo_url)};
  }

  inline std::vector<std::string> install_argv(const std::string &flatpak) {
    return {flatpak, "install", "--user", "--noninteractive", "-y", "--app", std::string(flathub_remote), "io.mgba.mGBA//stable"};
  }

  enum class remote_e { missing, trusted, unsuitable };

  // Flatpak's non-interactive table uses tabs and omits trailing empty columns.
  inline remote_e flathub_state(std::string_view output) {
    std::istringstream lines {std::string(output)};
    for (std::string line; std::getline(lines, line);) {
      std::istringstream columns(line);
      std::string name, url, options;
      std::getline(columns, name, '\t');
      if (name != flathub_remote) continue;
      std::getline(columns, url, '\t');
      std::getline(columns, options);
      const bool official = url == "https://dl.flathub.org/repo/" || url == "https://dl.flathub.org/repo";
      return official && options.find("no-gpg-verify") == std::string::npos &&
             options.find("disabled") == std::string::npos && options.find("oci") == std::string::npos
               ? remote_e::trusted : remote_e::unsuitable;
    }
    return remote_e::missing;
  }

  /// The last line Flatpak printed that says something, bounded; Flatpak ends a failure with its reason.
  inline std::string last_output_line(std::string_view output) {
    std::string_view last;
    std::size_t start = 0;
    while (start <= output.size()) {
      const auto end = output.find('\n', start);
      auto line = output.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
      // Progress redraws a line with carriage returns; only the final state of it counts.
      if (const auto carriage = line.rfind('\r'); carriage != std::string_view::npos) {
        line = line.substr(carriage + 1);
      }
      line = emulator_library::trim_view(line);
      if (!line.empty()) {
        last = line;
      }
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
    std::string message(last.substr(0, maximum_message_bytes));
    return message;
  }

  /**
   * @brief What a failed step says to the player, with Flatpak's own reason when it gave one.
   *
   * @param attempt what was being done, such as "Installing Eden from Flathub".
   */
  inline std::string failure_message(std::string_view attempt, const run_result_t &result) {
    if (result.timed_out) {
      return std::string(attempt) + " took too long and was stopped.";
    }
    const auto last_line = last_output_line(result.output);
    std::string_view reason = last_line;
    // Flatpak prefixes its reason with "error: "; the sentence already says it failed.
    if (constexpr std::string_view prefix = "error:"; reason.size() >= prefix.size() &&
                                                       std::equal(prefix.begin(), prefix.end(), reason.begin(), [](char a, char b) {
                                                         return a == std::tolower(static_cast<unsigned char>(b));
                                                       })) {
      reason = emulator_library::trim_view(reason.substr(prefix.size()));
    }
    if (reason.empty()) {
      return std::string(attempt) + " failed (exit status " + std::to_string(result.exit_status) + ").";
    }
    return std::string(attempt) + " failed: " + std::string(reason);
  }

  enum class start_e { started, already_running, not_installable };

  // One reviewed host-owned runtime. The worker is stopped and joined on shutdown.
  class installer_t {
  public:
    using locator_t = std::function<std::optional<std::string>()>;
    using detection_t = std::function<bool()>;

    installer_t(runner_t runner, locator_t locator):
        runner_(std::move(runner)), locator_(std::move(locator)) {}

    bool installable(const emulator_library::preset_t &preset) const {
      std::lock_guard lock(mutex_);
      return supported(preset) && locator_().has_value();
    }

    std::optional<job_t> job(std::string_view id) const {
      std::lock_guard lock(mutex_);
      return id == "mgba" ? job_ : std::nullopt;
    }

    start_e start(const emulator_library::preset_t &preset, detection_t detected) {
      std::lock_guard lock(mutex_);
      if (!supported(preset)) return start_e::not_installable;
      if (job_ && active(job_->state)) return start_e::already_running;
      const auto flatpak = locator_();
      if (!flatpak || !detected) return start_e::not_installable;

      const auto now = std::chrono::system_clock::now().time_since_epoch();
      const auto serial = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
      const auto generation = std::max<std::int64_t>(serial, job_ ? job_->generation + 1 : 1);
      job_ = job_t {state_e::installing, "Checking Flathub for this account.", now_seconds(), 0, generation};
      worker_ = std::jthread([this, binary = *flatpak, detected = std::move(detected)](std::stop_token stop) {
        job_t result;
        try {
          result = run_steps(binary, stop);
          const bool installed = detected();
          if (installed && (stop.stop_requested() || result.state == state_e::installed)) {
            result = {state_e::installed, "mGBA is installed."};
          } else if (stop.stop_requested()) {
            result = {state_e::cancelled, "Installation cancelled. Downloaded runtime files may remain."};
          } else if (result.state == state_e::installed) {
            result = {state_e::failed, "Flatpak finished, but Polaris could not detect mGBA. Check the installation and refresh."};
          }
        } catch (const std::exception &) {
          result = {state_e::failed, "Polaris could not check the mGBA installation. Refresh to check this PC."};
        }
        std::lock_guard finished(mutex_);
        job_->state = result.state;
        job_->message = std::move(result.message);
        job_->finished_at = now_seconds();
        idle_.notify_all();
      });
      return start_e::started;
    }

    bool cancel(std::int64_t generation) {
      std::lock_guard lock(mutex_);
      if (!job_ || job_->generation != generation || !active(job_->state)) return false;
      job_->state = state_e::cancelling;
      job_->message = "Stopping the installation and checking this PC.";
      worker_.request_stop();
      return true;
    }

    void reset_for_tests(runner_t runner, locator_t locator) {
      std::lock_guard lock(mutex_);
      if (job_ && active(job_->state)) throw std::logic_error("Installation is active");
      runner_ = std::move(runner);
      locator_ = std::move(locator);
      job_.reset();
    }

    bool wait_idle_for_tests(std::chrono::milliseconds timeout) {
      std::unique_lock lock(mutex_);
      return idle_.wait_for(lock, timeout, [this] { return !job_ || !active(job_->state); });
    }

  private:
    static bool supported(const emulator_library::preset_t &preset) {
      return preset.id == "mgba" && preset.flatpak_id == "io.mgba.mGBA";
    }

    static bool active(state_e state) {
      return state == state_e::installing || state == state_e::cancelling;
    }

    static std::int64_t now_seconds() {
      return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    job_t run_steps(const std::string &binary, std::stop_token stop) {
      auto inspect = [&] { return runner_(remotes_argv(binary), remotes_timeout, stop); };
      auto remote = inspect();
      auto failed = [](const run_result_t &r) { return r.exit_status != 0 || r.timed_out; };
      if (!failed(remote) && flathub_state(remote.output) == remote_e::missing && !stop.stop_requested()) {
        const auto added = runner_(remote_add_argv(binary), remote_add_timeout, stop);
        if (failed(added)) return {state_e::failed, failure_message("Adding Flathub for this account", added)};
        remote = inspect();
      }
      if (failed(remote)) return {state_e::failed, failure_message("Checking Flathub for this account", remote)};
      if (flathub_state(remote.output) != remote_e::trusted)
        return {state_e::failed, "This account's Flathub remote must use the official HTTPS repository and signature verification. Its settings were preserved."};
      if (!stop.stop_requested()) {
        {
          std::lock_guard lock(mutex_);
          if (job_->state == state_e::installing) job_->message = "Installing mGBA and its required runtime for this account.";
        }
        const auto result = runner_(install_argv(binary), install_timeout, stop);
        if (failed(result)) return {state_e::failed, failure_message("Installing mGBA from Flathub", result)};
      }
      return {state_e::installed, {}};
    }

    mutable std::mutex mutex_;
    std::condition_variable idle_;
    runner_t runner_;
    locator_t locator_;
    std::optional<job_t> job_;
    std::jthread worker_;
  };
}  // namespace emulator_install
