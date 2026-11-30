/**
 * @file src/process.cpp
 * @brief Definitions for the startup and shutdown of the apps started by a streaming Session.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#ifndef BOOST_PROCESS_VERSION
 #define BOOST_PROCESS_VERSION 1
#endif
// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <iomanip>
#include <locale>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <stdexcept>
#include <vector>
#ifndef _WIN32
  #include <sys/wait.h>
#endif

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/program_options/parsers.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#ifdef __linux__
  #include "platform/linux/process_environment.h"
  #include <boost/process/v1/env.hpp>
  #include <boost/process/v1/handles.hpp>
  #include <boost/process/v1/io.hpp>
  #include <boost/process/v1/start_dir.hpp>
#endif
#include <openssl/rand.h>

// local includes
#include "client_profiles.h"
#include "config.h"
#include "posix_child_reaper.h"
#include "crypto.h"
#include "display_device.h"
#include "file_handler.h"
#include "globals.h"
#include "logging.h"
#include "platform/common.h"
#include "confighttp.h"
#include "process.h"
#include "httpcommon.h"
#include "input.h"
#include "retained_gamepad.h"
#include "system_tray.h"
#include "stream.h"
#include "utility.h"
#include "emulator_library.h"
#include "launch_failure.h"
#include "video.h"
#include "uuid.h"
#include "verified_action.h"

#ifdef _WIN32
  // from_utf8() string conversion function
  #include "platform/windows/misc.h"
  #include "platform/windows/utils.h"
  #include <Windows.h>

  // _SH constants for _wfsopen()
  #include <share.h>
#elif __linux__
  #include "platform/linux/desktop_takeover.h"
  #include "platform/linux/virtual_display.h"
  #include "platform/linux/stream_display_policy.h"
  #include "platform/linux/stream_runtime.h"
  #include "platform/linux/private_session_attach.h"
  #include "platform/linux/flatpak_session_instances.h"
  #include "platform/linux/private_app_stop.h"
  #include "platform/linux/session_launch_linux.h"
  #include "platform/linux/display_topology.h"
  #include "platform/linux/gamescope_process.h"
  #include "platform/linux/game_mode_host.h"
  #include "platform/linux/multiseat_launch_service.h"
  #include "platform/linux/steam_title_process.h"
  #include "platform/linux/gamescope_session_helper.h"
  #include "platform/linux/input/inputtino_gamepad_isolation.h"
  #include <dirent.h>
  #include <fcntl.h>
  #include <poll.h>
  #include <pwd.h>
  #include <signal.h>
  #include <time.h>
  #include <sys/stat.h>
  #include <sys/syscall.h>
  #include <unistd.h>
  #include "platform/linux/session_media.h"
  #ifdef POLARIS_BUILD_PORTAL
    #include "platform/linux/portal_session.h"
  #endif
#endif

#include "device_db.h"
#include "launch_profile.h"
#include "doctor_trial.h"
#include "doctor_v2.h"
#include "ai_optimizer.h"
#include "browser_stream.h"
#include "stream_stats.h"
#include "game_classifier.h"
#include "game_library_scanner.h"
#include "library_catalog_host.h"
#include "library_catalog_local_games.h"
#include "generated/polaris_v1_contract.h"

namespace v1 = polaris::contract::v1;

namespace proc {
  using namespace std::literals;
  namespace pt = boost::property_tree;

  proc_t proc;

  int input_only_app_id = -1;
  std::string input_only_app_id_str;
  int terminate_app_id = -1;
  std::string terminate_app_id_str;

  constexpr auto nested_gamescope_start_timeout = 120s;

  // Teardown gets its own bounded budget below startup. The nested stop phases
  // are deliberately sequential: retire exact-session Steam and its primary
  // child, fence every private Gamescope group, retire exact-session Xwayland,
  // prove orphan sockets safe, then commit the standalone/managed handoff. A
  // physical full-session teardown exhausted the old 30s caller budget after
  // the compositor fence had already committed, so Polaris killed a healthy
  // recovery transaction before it could publish completion. Sixty seconds
  // covers the helper's default bounded waits and ownership scans without
  // permitting the two-minute startup budget to become a teardown stall.
  constexpr auto nested_gamescope_stop_timeout = 60s;

  session_stop_outcome_t evaluate_session_stop_request(
    bool can_launch,
    bool has_running_app,
    int active_sessions,
    bool owned_by_client,
    rtsp_stream::session_role_e requester_role,
    bool stop_in_progress,
    bool token_matches
  ) {
    if (!can_launch) {
      return session_stop_outcome_t::permission_denied;
    }
    if (stop_in_progress) {
      return session_stop_outcome_t::stop_in_progress;
    }
    if (!has_running_app && active_sessions <= 0) {
      return session_stop_outcome_t::no_active_session;
    }
    if (requester_role == rtsp_stream::session_role_e::viewer) {
      return session_stop_outcome_t::viewer_forbidden;
    }
    // Live RTSP controller may stop even if launch-owner uuid drifted (e.g.
    // browser-stream handoff, residual app after client reconnect). Prefer
    // controller role over strict launch-owner match so quit is not 470 while
    // the stream still ends from process death.
    if (has_running_app && !owned_by_client &&
        requester_role != rtsp_stream::session_role_e::controller) {
      return session_stop_outcome_t::other_owner;
    }
    if (!has_running_app && requester_role != rtsp_stream::session_role_e::controller) {
      return session_stop_outcome_t::uncontrolled_stream;
    }
    if (!token_matches) {
      return session_stop_outcome_t::token_mismatch;
    }
    return session_stop_outcome_t::allowed;
  }

  bool session_token_matches_active(std::string_view expected_token, std::string_view active_token) {
    return !expected_token.empty() &&
           !active_token.empty() &&
           crypto::constant_time_equals(expected_token, active_token);
  }

  bool session_stop_token_matches(
    bool require_exact_token,
    std::string_view expected_token,
    std::string_view active_token,
    const std::vector<std::string> &requester_rtsp_tokens
  ) {
    if (!require_exact_token) {
      return true;
    }
    if (session_token_matches_active(expected_token, active_token)) {
      return true;
    }
    return std::any_of(
      requester_rtsp_tokens.begin(),
      requester_rtsp_tokens.end(),
      [expected_token](const std::string &candidate) {
        return session_token_matches_active(expected_token, candidate);
      }
    );
  }

  void session_lifecycle_gate_t::begin_launch(const std::function<void()> &on_admitted) {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state == state_e::idle && !_stop_waiting && !_launch_to_stop_handoff &&
             _rtsp_setups_in_flight == 0 && !_restore_fenced;
    });
    _state = state_e::launching;
    if (on_admitted) {
      on_admitted();
    }
  }

  std::optional<std::uint64_t> session_lifecycle_gate_t::capture_launch_generation() const {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state != state_e::snapshotting && !_launch_to_stop_handoff &&
             _rtsp_setups_in_flight == 0;
    });
    if (_state != state_e::idle || _stop_waiting || _restore_fenced) {
      return std::nullopt;
    }
    return _generation;
  }

  bool session_lifecycle_gate_t::try_begin_rtsp_launch() {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state != state_e::snapshotting && !_launch_to_stop_handoff &&
             _rtsp_setups_in_flight == 0;
    });
    if (_state != state_e::idle || _stop_waiting || _restore_fenced) {
      return false;
    }
    _state = state_e::launching;
    return true;
  }

  std::optional<std::uint64_t> session_lifecycle_gate_t::try_idle_generation() const {
    std::unique_lock lock(_mutex, std::try_to_lock);
    if (!lock.owns_lock() || _state != state_e::idle || _stop_waiting || _launch_to_stop_handoff ||
        _restore_fenced || _rtsp_setups_in_flight) return std::nullopt;
    return _generation;
  }

  bool session_lifecycle_gate_t::try_begin_rtsp_launch(
      std::uint64_t expected_generation, const std::function<void()> &on_admitted) {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state != state_e::snapshotting && !_launch_to_stop_handoff &&
             _rtsp_setups_in_flight == 0;
    });
    if (_state != state_e::idle || _stop_waiting || _restore_fenced || _generation != expected_generation) {
      return false;
    }
    _state = state_e::launching;
    if (on_admitted) {
      on_admitted();
    }
    return true;
  }

  bool session_lifecycle_gate_t::try_begin_rtsp_setup(
      std::uint64_t expected_generation) {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state != state_e::snapshotting && !_launch_to_stop_handoff;
    });
    if (_state != state_e::idle || _stop_waiting || _restore_fenced ||
        _generation != expected_generation) {
      return false;
    }
    ++_rtsp_setups_in_flight;
    return true;
  }

  void session_lifecycle_gate_t::finish_rtsp_setup() {
    std::lock_guard lock(_mutex);
    if (_rtsp_setups_in_flight == 0) {
      return;
    }
    --_rtsp_setups_in_flight;
    _changed.notify_all();
  }

  bool session_lifecycle_gate_t::begin_stop(const std::function<void()> &cancel_launch,
                                           const std::function<bool()> &admissible) {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state != state_e::snapshotting && !_launch_to_stop_handoff;
    });
    if (_state == state_e::stopping || _stop_waiting || (admissible && !admissible())) {
      return false;
    }
    _stop_waiting = true;
    _last_stop_committed = false;
    ++_generation;
    _changed.notify_all();
    if (cancel_launch) {
      lock.unlock();
      try {
        cancel_launch();
      } catch (...) {
        lock.lock();
        // This attempt owns stop_waiting. No queued cleanup exists; preserve the original
        // exception and spent generation, releasing only this admission claim.
        _stop_waiting = false;
        _changed.notify_all();
        throw;
      }
      lock.lock();
    }
    _changed.wait(lock, [this]() {
      return _state != state_e::launching && _rtsp_setups_in_flight == 0;
    });
    _stop_waiting = false;
    _state = state_e::stopping;
    return true;
  }

  bool session_lifecycle_gate_t::begin_stop_if(
      const std::function<bool()> &condition) {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _stop_waiting ||
             _state == state_e::stopping ||
             (_state == state_e::idle && !_launch_to_stop_handoff &&
              _rtsp_setups_in_flight == 0);
    });
    if (_state != state_e::idle || _stop_waiting || _launch_to_stop_handoff ||
        !condition()) {
      return false;
    }
    _last_stop_committed = false;
    ++_generation;
    _state = state_e::stopping;
    _changed.notify_all();
    return true;
  }

  bool session_lifecycle_gate_t::transition_launch_to_stop() {
    std::unique_lock lock(_mutex);
    if (_state != state_e::launching) {
      return false;
    }
    if (_stop_waiting) {
      _launch_to_stop_handoff = true;
      _state = state_e::idle;
      _changed.notify_all();
      _changed.wait(lock, [this]() {
        return _state == state_e::idle && !_stop_waiting;
      });
      if (_last_stop_committed) {
        _launch_to_stop_handoff = false;
        _changed.notify_all();
        return false;
      }
      ++_generation;
      _state = state_e::stopping;
      _launch_to_stop_handoff = false;
      _changed.notify_all();
      return true;
    }
    ++_generation;
    _state = state_e::stopping;
    return true;
  }

  void session_lifecycle_gate_t::begin_snapshot() {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _state == state_e::idle && !_stop_waiting && !_launch_to_stop_handoff;
    });
    _state = state_e::snapshotting;
  }

  bool session_lifecycle_gate_t::try_begin_snapshot() {
    std::unique_lock lock(_mutex);
    _changed.wait(lock, [this]() {
      return _stop_waiting ||
             _launch_to_stop_handoff ||
             (_state != state_e::launching && _state != state_e::snapshotting);
    });
    if (_state != state_e::idle || _stop_waiting || _launch_to_stop_handoff) {
      return false;
    }
    _state = state_e::snapshotting;
    return true;
  }

  bool session_lifecycle_gate_t::try_begin_snapshot_now() {
    std::unique_lock lock(_mutex, std::try_to_lock);
    if (!lock.owns_lock() || _state != state_e::idle || _stop_waiting ||
        _launch_to_stop_handoff || _restore_fenced) return false;
    _state = state_e::snapshotting;
    return true;
  }

  void session_lifecycle_gate_t::finish_snapshot() {
    std::lock_guard lock(_mutex);
    if (_state == state_e::snapshotting) {
      _state = state_e::idle;
      _changed.notify_all();
    }
  }

  session_snapshot_guard_t::session_snapshot_guard_t(session_lifecycle_gate_t &gate):
      _gate(&gate) {
    _gate->begin_snapshot();
  }

  session_snapshot_guard_t session_snapshot_guard_t::try_acquire(session_lifecycle_gate_t &gate) {
    session_snapshot_guard_t guard;
    if (gate.try_begin_snapshot()) {
      guard._gate = &gate;
    }
    return guard;
  }

  session_snapshot_guard_t session_snapshot_guard_t::try_acquire_now(session_lifecycle_gate_t &gate) {
    session_snapshot_guard_t guard;
    if (gate.try_begin_snapshot_now()) guard._gate = &gate;
    return guard;
  }

  bool session_snapshot_guard_t::owns_snapshot() const {
    return _gate != nullptr;
  }

  session_snapshot_guard_t::~session_snapshot_guard_t() {
    if (_gate) {
      _gate->finish_snapshot();
    }
  }

  session_snapshot_guard_t::session_snapshot_guard_t(session_snapshot_guard_t &&other) noexcept:
      _gate(std::exchange(other._gate, nullptr)) {}

  void session_lifecycle_gate_t::finish_launch(const std::function<void()> &before_release) {
    std::lock_guard lock(_mutex);
    if (_state == state_e::launching) {
      if (before_release) {
        before_release();
      }
      _state = state_e::idle;
      _changed.notify_all();
    }
  }

  void session_lifecycle_gate_t::finish_stop(bool committed,
                                            std::atomic<const void *> *projection,
                                            const void *ticket_identity) {
    std::lock_guard lock(_mutex);
    if (_state == state_e::stopping) {
      // Clear only this ticket, under the admission lock, before any new launch can enter.
      // A projection must never survive into a replacement generation's launching state.
      if (projection) projection->compare_exchange_strong(ticket_identity, nullptr);
      _last_stop_committed = committed;
      _state = state_e::idle;
      _changed.notify_all();
    }
  }

  bool session_lifecycle_gate_t::stop_in_progress() const {
    std::lock_guard lock(_mutex);
    return _state == state_e::stopping || _stop_waiting || _launch_to_stop_handoff;
  }

  bool session_lifecycle_gate_t::try_fence_restore() {
    std::lock_guard lock(_mutex);
    // Claimed under the same lock every admission takes, so there is no moment in which a launch
    // was admitted but the restore does not know, or the restore was claimed but a launch gets in.
    if (_state == state_e::launching || _launch_to_stop_handoff || _rtsp_setups_in_flight > 0 || _restore_fenced) {
      return false;
    }
    _restore_fenced = true;
    return true;
  }

  void session_lifecycle_gate_t::release_restore_fence() {
    std::lock_guard lock(_mutex);
    _restore_fenced = false;
    _changed.notify_all();
  }

  bool session_lifecycle_gate_t::restore_fenced() const {
    std::lock_guard lock(_mutex);
    return _restore_fenced;
  }

  launcher_identity_t launcher_identity_from_lutris_runner(const std::string &runner) {
    auto normalized = boost::to_lower_copy(boost::trim_copy(runner));

    // Lutris runner ids, mapped only where the runner determines the answer.
    // The steam runner can launch native or Proton titles alike, so it names a
    // runtime but no platform; anything unrecognized stays empty because a
    // wrong badge in a client library is worse than a missing one.
    if (normalized == "wine") {
      return {"windows", "wine"};
    }
    if (normalized == "proton") {
      return {"windows", "proton"};
    }
    if (normalized == "umu") {
      return {"windows", "umu"};
    }
    if (normalized == "linux") {
      return {"linux", "native"};
    }
    if (normalized == "steam") {
      return {"", "steam"};
    }
    return {"", ""};
  }

  emulator_identity_t launcher_identity_from_emulator(const std::string &emulator) {
    const auto normalized = boost::to_lower_copy(boost::trim_copy(emulator));
    if (normalized.empty()) {
      return {};
    }
    if (normalized == emulator_library::custom_emulator_id) {
      return {"", "", std::string(emulator_library::custom_emulator_id), "Custom emulator"};
    }
    const auto *preset = emulator_library::find_preset(normalized);
    if (preset == nullptr) {
      return {};
    }
    return {
      std::string(preset->platform_id),
      std::string(preset->platform),
      std::string(preset->id),
      std::string(preset->label),
    };
  }

  nlohmann::json launcher_metadata_for_app(const ctx_t &app, const game_library::heroic_runtime_snapshot_t &heroic) {
    auto metadata = nlohmann::json::object();
    if (boost::iequals(app.source, "heroic")) {
      const auto game = game_library::heroic_game_from_metadata(
        app.heroic_app_name, app.heroic_store, app.heroic_runner, app.heroic_install);
      if (!game) return metadata;
      const auto found = heroic.find({game->install, game->store, game->app_name});
      auto platform = game_library::normalize_heroic_platform(app.heroic_platform, false);
      if (platform.empty() && found != heroic.end()) platform = found->second.platform;
      if (!platform.empty()) {
        // Nova's shared contract calls the platform macos; Heroic records mac.
        metadata[v1::game::platform] = platform == "mac" ? "macos" : platform;
      }
      if (found != heroic.end() && !found->second.runtime.empty()) {
        const auto &identity = found->second;
        metadata[v1::game::runtime] = identity.runtime;
        if (!identity.runtime_name.empty()) metadata[v1::game::runtime_label] = identity.runtime_name;
      }
      return metadata;
    }

    if (const auto identity = launcher_identity_from_lutris_runner(app.lutris_runner); !identity.runtime.empty()) {
      if (!identity.platform.empty()) metadata[v1::game::platform] = identity.platform;
      metadata[v1::game::runtime] = identity.runtime;
    }
    if (boost::iequals(app.source, "emulator")) {
      const auto identity = launcher_identity_from_emulator(app.emulator);
      if (!identity.platform.empty()) metadata[v1::game::platform] = identity.platform;
      if (!identity.platform_label.empty()) metadata[v1::game::platform_label] = identity.platform_label;
      if (!identity.runtime.empty()) metadata[v1::game::runtime] = identity.runtime;
      if (!identity.runtime_label.empty()) metadata[v1::game::runtime_label] = identity.runtime_label;
      metadata[v1::game::emulator] = app.emulator;
    }
    return metadata;
  }

  std::string normalize_steam_launch_mode(std::string mode) {
    boost::trim(mode);
    boost::to_lower(mode);
    if (mode == "big-picture" || mode == "big_picture" || mode == "bigpicture" || mode == "gamepadui") {
      return std::string {STEAM_LAUNCH_MODE_BIG_PICTURE};
    }
    return std::string {STEAM_LAUNCH_MODE_DIRECT};
  }

  bool is_valid_steam_launch_mode(std::string_view mode) {
    const auto raw = boost::to_lower_copy(boost::trim_copy(std::string {mode}));
    return raw == "direct" ||
           raw == "big-picture" ||
           raw == "big_picture" ||
           raw == "bigpicture" ||
           raw == "gamepadui";
  }

  bool steam_launch_mode_is_big_picture(std::string_view mode) {
    return normalize_steam_launch_mode(std::string {mode}) == STEAM_LAUNCH_MODE_BIG_PICTURE;
  }

  namespace {
    bool should_publish_stream_ended_after_terminate(bool had_running_app, int active_sessions, std::string_view session_state, bool cleanup_complete) {
      return cleanup_complete &&
             (had_running_app || session_state == "tearing_down"sv) &&
             active_sessions == 0 &&
             (session_state == "paused"sv || session_state == "tearing_down"sv);
    }

    struct host_pause_session_classification_t {
      bool network_risk = false;
      bool pacing_risk = false;
      bool capture_fallback = false;
      bool encoder_risk = false;
      bool hdr_risk = false;
      bool decoder_risk = false;
      bool virtual_display_risk = false;
      bool host_render_limited = false;
      bool av1_codec = false;
      std::string capture_path;
      std::string codec_lower;
      std::string primary_issue = "steady";
      std::vector<std::string> issues;
      std::string health_grade = "good";
    };

    host_pause_session_classification_t classify_host_pause_session(
        const stream_stats::stats_t &stats,
        double target_fps,
        bool current_virtual_display) {
      host_pause_session_classification_t classification;
      const bool meaningful_fps_shortfall =
        stream_stats::is_meaningful_fps_shortfall(target_fps, stats.fps);
      const bool source_cadence_available =
        stats.capture_source_fps > 0.0 && target_fps > 0.0;
      const bool source_cadence_confirms_motion =
        source_cadence_available && stats.capture_source_fps >= target_fps * 0.85;
      const bool static_or_duplicate_content =
        stats.duplicate_frame_ratio >= 0.50 ||
        (source_cadence_available && stats.capture_source_fps < target_fps * 0.50 &&
         stats.duplicate_frame_ratio >= 0.10);
      // The last verdict the window judged, not the newest reading's debounce. Not the served one:
      // this runs at teardown, after the control stream is gone and its readings have stopped, so
      // its freshness gates would read every abrupt disconnect as a clean network.
      classification.network_risk = stats.network_verdict.risk;
      classification.pacing_risk =
        stats.dropped_frame_ratio >= 0.04 ||
        (!static_or_duplicate_content &&
         (stats.frame_jitter_ms >= 2.2 ||
          (meaningful_fps_shortfall && source_cadence_confirms_motion)));
      classification.capture_fallback = stream_stats::capture_path_uses_cpu_copy(stats);
      classification.capture_path = stream_stats::capture_path_summary(stats);
      classification.encoder_risk = stats.encode_time_ms >= 11.0 || stats.avg_frame_age_ms >= 18.0;
      classification.hdr_risk = stats.dynamic_range > 0 &&
                                (classification.pacing_risk || classification.encoder_risk);
      classification.codec_lower = boost::algorithm::to_lower_copy(stats.codec);
      classification.av1_codec = classification.codec_lower.find("av1") != std::string::npos;
      classification.decoder_risk = classification.av1_codec &&
                                    classification.pacing_risk &&
                                    !classification.network_risk;
      classification.virtual_display_risk = current_virtual_display &&
                                            (classification.pacing_risk ||
                                             classification.capture_fallback ||
                                             classification.hdr_risk);
      classification.host_render_limited =
        classification.pacing_risk &&
        !classification.network_risk &&
        !classification.capture_fallback &&
        !classification.encoder_risk &&
        !classification.hdr_risk &&
        !classification.decoder_risk &&
        !classification.virtual_display_risk &&
        (meaningful_fps_shortfall || stats.dropped_frame_ratio >= 0.03);

      if (classification.network_risk) classification.primary_issue = "network_jitter";
      else if (classification.hdr_risk) classification.primary_issue = "hdr_path";
      else if (classification.virtual_display_risk) classification.primary_issue = "virtual_display_path";
      else if (classification.decoder_risk) classification.primary_issue = "decoder_path";
      else if (classification.capture_fallback) classification.primary_issue = "capture_fallback";
      else if (classification.host_render_limited) classification.primary_issue = "host_render_limited";
      else if (classification.pacing_risk) classification.primary_issue = "frame_pacing";
      else if (classification.encoder_risk) classification.primary_issue = "encoder_load";

      if (classification.network_risk) classification.issues.push_back("network_jitter");
      if (classification.host_render_limited) classification.issues.push_back("host_render_limited");
      else if (classification.pacing_risk) classification.issues.push_back("frame_pacing");
      if (classification.capture_fallback) classification.issues.push_back("capture_fallback");
      if (classification.encoder_risk) classification.issues.push_back("encoder_load");
      if (classification.hdr_risk) classification.issues.push_back("hdr_path");
      if (classification.decoder_risk) classification.issues.push_back("decoder_path");
      if (classification.virtual_display_risk) classification.issues.push_back("virtual_display_path");

      const int concern_count =
        static_cast<int>(classification.network_risk) +
        static_cast<int>(classification.pacing_risk) +
        static_cast<int>(classification.capture_fallback) +
        static_cast<int>(classification.encoder_risk) +
        static_cast<int>(classification.hdr_risk) +
        static_cast<int>(classification.decoder_risk) +
        static_cast<int>(classification.virtual_display_risk);
      classification.health_grade =
        concern_count >= 2 || classification.hdr_risk || classification.decoder_risk ? "degraded" :
        concern_count == 1 ? "watch" :
        "good";
      return classification;
    }

    void publish_stream_ended_after_terminate_if_needed(bool had_running_app, bool cleanup_complete) {
      if (!should_publish_stream_ended_after_terminate(had_running_app, stream::session::active_count(), confighttp::get_session_state(), cleanup_complete)) {
        return;
      }

      confighttp::set_session_state(confighttp::session_state_e::idle);
      confighttp::emit_session_event("stream_ended", "All sessions ended");
    }

    /**
     * Says the host is ending a stream before its teardown starts, when nothing has said so yet.
     *
     * A requested End publishes tearing_down before it stops anything. The app exiting by itself,
     * and every other end that comes through terminate() alone, published nothing: the session
     * status read "streaming" through the whole teardown, after the client's control stream had
     * closed. Nova checked the host after that close, read a live session and relaunched the app
     * the host had just ended (#568, Nova #409). The stream's own end still publishes idle.
     */
    void publish_host_ending_stream_if_needed(const std::string &reason) {
      if (stream::session::active_host_count() == 0 || confighttp::get_session_state() != "streaming"sv) {
        return;
      }

      confighttp::set_session_state(confighttp::session_state_e::tearing_down);
      confighttp::emit_session_event("stream_stopping", reason.empty() ? std::string {"The host is ending the session"} : "The host is ending the session because " + reason);
    }

    std::string generate_session_token() {
      std::array<unsigned char, 16> raw {};
      RAND_bytes(raw.data(), raw.size());
      return util::hex_vec(raw, true);
    }

    std::string json_app_label(const nlohmann::json &app) {
      if (app.is_object()) {
        if (const auto it = app.find("name"); it != app.end() && it->is_string()) {
          return it->get<std::string>();
        }
        if (const auto it = app.find("uuid"); it != app.end() && it->is_string()) {
          return it->get<std::string>();
        }
      }

      return "(unnamed)";
    }

    std::string normalized_json_string(const std::string &value) {
      auto normalized = boost::algorithm::trim_copy(value);
      boost::algorithm::to_lower(normalized);
      return normalized;
    }

    std::string json_string_member_or(const nlohmann::json &node, const char *key, const std::string &default_value = {}) {
      if (!node.is_object()) {
        return default_value;
      }

      const auto it = node.find(key);
      if (it == node.end() || !it->is_string()) {
        return default_value;
      }

      return it->get<std::string>();
    }

    bool is_steam_big_picture_name(const std::string &name) {
      return boost::iequals(boost::trim_copy(name), "Steam Big Picture");
    }

    // The entry that opens Heroic itself, as the import publishes it or as an older build did:
    // a Heroic source, no game identity, and nothing but the launcher as its command.
    bool is_heroic_launcher_app(const nlohmann::json &app) {
      if (!app.is_object() || !boost::iequals(json_string_member_or(app, "source"), "heroic") ||
          !json_string_member_or(app, "heroic-app-name").empty()) {
        return false;
      }

      const auto is_launcher_command = [](const std::string &value) {
        const auto trimmed = boost::trim_copy(value);
        return boost::iequals(trimmed, game_library::heroic_launcher_command(game_library::launcher_install_t::native)) ||
               boost::iequals(trimmed, game_library::heroic_launcher_command(game_library::launcher_install_t::flatpak)) ||
               boost::iequals(trimmed, "heroic");
      };
      if (is_launcher_command(json_string_member_or(app, "cmd"))) {
        return true;
      }
      if (!app.contains("detached") || !app["detached"].is_array()) {
        return false;
      }
      return std::any_of(app["detached"].begin(), app["detached"].end(), [&](const nlohmann::json &detached) {
        return detached.is_string() && is_launcher_command(detached.get<std::string>());
      });
    }



    bool command_contains_steam_big_picture_open(const std::string &cmd) {
      return boost::icontains(cmd, "steam://open/bigpicture");
    }

    bool command_contains_steam_big_picture_close(const std::string &cmd) {
      return boost::icontains(cmd, "steam://close/bigpicture");
    }

    bool command_contains_steam_game_launch_uri(const std::string &cmd) {
      return boost::icontains(cmd, "steam://rungameid/");
    }

    bool command_contains_steam_applaunch(const std::string &cmd) {
      return boost::icontains(cmd, "-applaunch");
    }

    bool command_contains_steam_gamepadui_flag(const std::string &cmd) {
      return boost::icontains(cmd, "steam -gamepadui");
    }

    bool command_uses_steam_gamepadui_flag(const std::string &cmd) {
      return command_contains_steam_gamepadui_flag(cmd) &&
             !command_contains_steam_applaunch(cmd) &&
             !command_contains_steam_game_launch_uri(cmd);
    }

    bool command_targets_steam_big_picture(const std::string &cmd) {
      return command_contains_steam_big_picture_open(cmd) ||
             command_contains_steam_big_picture_close(cmd) ||
             command_uses_steam_gamepadui_flag(cmd);
    }

    bool daemon_shutdown_requested() {
      if (!mail::man) {
        return false;
      }

      auto shutdown_event = mail::man->event<bool>(mail::shutdown);
      return shutdown_event && shutdown_event->peek();
    }

    bool is_steam_big_picture_app(const proc::ctx_t &ctx) {
      if (is_steam_big_picture_name(ctx.name)) {
        return true;
      }

      if ((!ctx.steam_appid.empty() || boost::iequals(ctx.source, "steam")) &&
          !is_steam_big_picture_name(ctx.name)) {
        return false;
      }

      if (command_targets_steam_big_picture(ctx.cmd)) {
        return true;
      }

      if (std::any_of(ctx.detached.begin(), ctx.detached.end(), command_targets_steam_big_picture)) {
        return true;
      }

      return std::any_of(ctx.prep_cmds.begin(), ctx.prep_cmds.end(), [](const proc::cmd_t &cmd) {
        return command_targets_steam_big_picture(cmd.do_cmd) ||
               command_targets_steam_big_picture(cmd.undo_cmd);
      });
    }

    std::string steam_big_picture_command_prefix(const std::string &cmd) {
      return boost::istarts_with(boost::trim_copy(cmd), "setsid ") ? "setsid " : "";
    }

    [[maybe_unused]] std::string canonical_steam_big_picture_command(const std::string &reference_cmd, std::string_view action) {
      return steam_big_picture_command_prefix(reference_cmd) + "steam steam://" + std::string(action);
    }

    bool is_flatpak_steam_command(const std::string &cmd) {
      return cmd.starts_with("setsid flatpak run com.valvesoftware.Steam ") ||
             cmd.starts_with("setsid -f flatpak run com.valvesoftware.Steam ") ||
             cmd.starts_with("flatpak run com.valvesoftware.Steam ");
    }

    std::string canonical_steam_shutdown_command(const std::string &reference_cmd) {
#ifdef __linux__
      if (is_flatpak_steam_command(reference_cmd)) return "setsid -f flatpak run com.valvesoftware.Steam -shutdown";
      if (boost::istarts_with(boost::trim_copy(reference_cmd), "setsid ")) {
        return "setsid -f steam -shutdown";
      }
#endif
      return steam_big_picture_command_prefix(reference_cmd) + "steam -shutdown";
    }

    std::string canonical_steam_library_bootstrap_command(const std::string &reference_cmd) {
      return steam_big_picture_command_prefix(reference_cmd.empty() ? "steam" : reference_cmd) + "steam -gamepadui";
    }

    std::optional<std::string> extract_steam_appid_from_command(const std::string &cmd) {
      auto extract_digits = [&](size_t pos) -> std::optional<std::string> {
        while (pos < cmd.size() && std::isspace(static_cast<unsigned char>(cmd[pos]))) {
          ++pos;
        }

        size_t start = pos;
        while (pos < cmd.size() && std::isdigit(static_cast<unsigned char>(cmd[pos]))) {
          ++pos;
        }

        if (start == pos) {
          return std::nullopt;
        }

        return cmd.substr(start, pos - start);
      };

      std::string lower = boost::to_lower_copy(cmd);

      if (auto pos = lower.find("steam://rungameid/"); pos != std::string::npos) {
        return extract_digits(pos + std::string("steam://rungameid/").size());
      }

      if (auto pos = lower.find("-applaunch"); pos != std::string::npos) {
        return extract_digits(pos + std::string("-applaunch").size());
      }

      // polaris-gamescope-session prep: ".../polaris-gamescope-session start <appid>"
      // Used to unwrap mode-hardwired lea apps.json entries (SB-5).
      if (boost::icontains(lower, "polaris-gamescope-session")) {
        if (auto pos = lower.rfind(" start "); pos != std::string::npos) {
          if (auto id = extract_digits(pos + std::string(" start ").size()); id) {
            return id;
          }
        }
      }

      return std::nullopt;
    }

    bool command_uses_polaris_gamescope_session(const std::string &cmd) {
      return boost::icontains(cmd, "polaris-gamescope-session");
    }

    std::string canonical_steam_library_big_picture_followup_command(const std::string &reference_cmd, const std::string &appid) {
      return steam_big_picture_command_prefix(reference_cmd.empty() ? "steam" : reference_cmd) +
        "bash -lc \"sleep 6; steam steam://rungameid/" + appid +
        " >/dev/null 2>&1 || true; sleep 4; exec steam -applaunch " + appid +
        " >/dev/null 2>&1 || true\"";
    }

    std::vector<std::string> canonical_steam_library_launch_commands(
      const std::string &reference_cmd,
      const std::string &appid,
      const std::string &mode = std::string {proc::STEAM_LAUNCH_MODE_DIRECT}
    ) {
      if (is_flatpak_steam_command(reference_cmd)) {
        const std::string steam = "flatpak run com.valvesoftware.Steam";
        if (proc::steam_launch_mode_is_big_picture(mode)) {
          return {"setsid " + steam + " -gamepadui", "setsid bash -lc \"sleep 6; " + steam +
                  " steam://rungameid/" + appid + " >/dev/null 2>&1 || true; sleep 4; exec " +
                  steam + " -applaunch " + appid + " >/dev/null 2>&1 || true\""};
        }
        return {"setsid " + steam + " steam://rungameid/" + appid};
      }
      if (proc::steam_launch_mode_is_big_picture(mode)) {
        return {
          canonical_steam_library_bootstrap_command(reference_cmd),
          canonical_steam_library_big_picture_followup_command(reference_cmd, appid)
        };
      }

      return {
        steam_big_picture_command_prefix(reference_cmd.empty() ? "steam" : reference_cmd) +
          "steam steam://rungameid/" + appid
      };
    }

    bool command_is_steam_library_launch_component(const std::string &cmd) {
      return command_contains_steam_game_launch_uri(cmd) ||
             command_contains_steam_applaunch(cmd) ||
             command_contains_steam_gamepadui_flag(cmd);
    }

    bool command_requests_steam_shutdown(const std::string &cmd) {
      return boost::icontains(cmd, "steam -shutdown");
    }

#ifdef __linux__
    bool proc_environ_contains_exact_entry(
      std::string_view environ,
      std::string_view key,
      std::string_view value
    ) {
      if (key.empty() || value.empty()) {
        return false;
      }
      const auto expected = std::string {key} + "=" + std::string {value};
      std::size_t start = 0;
      while (start < environ.size()) {
        const auto end = environ.find('\0', start);
        if (end == std::string_view::npos) {
          return false;
        }
        if (environ.substr(start, end - start) == expected) {
          return true;
        }
        start = end + 1;
      }
      return false;
    }

    bool proc_environ_matches_isolated_session(
      std::string_view environ,
      std::string_view session_instance_id
    ) {
      return proc_environ_contains_exact_entry(
        environ,
        "POLARIS_SESSION_INSTANCE_ID"sv,
        session_instance_id
      );
    }

    // This reserved marker records Polaris private-session provenance. It is
    // not authentication against another same-user process deliberately
    // forging its environment. Unknown or unreadable ownership still fails
    // closed in the desktop launch guard below.
    bool proc_environ_is_polaris_private_session(std::string_view environ) {
      return proc_environ_contains_exact_entry(
        environ,
        "POLARIS_PRIVATE_SESSION"sv,
        "1"sv
      );
    }

    std::string steam_appid_for_context(const proc::ctx_t &ctx) {
      if (!ctx.steam_appid.empty()) {
        return ctx.steam_appid;
      }

      if (auto appid = extract_steam_appid_from_command(ctx.cmd)) {
        return *appid;
      }

      for (const auto &cmd : ctx.detached) {
        if (auto appid = extract_steam_appid_from_command(cmd)) {
          return *appid;
        }
      }

      return {};
    }

    struct nested_gamescope_session_target_t {
      bool eligible = false;
      std::string appid;
    };

    nested_gamescope_session_target_t resolve_nested_gamescope_session_target(
      bool gamescope_stream_session,
      const proc::ctx_t &ctx
    ) {
      if (!gamescope_stream_session) {
        return {};
      }

      if (auto appid = steam_appid_for_context(ctx); !appid.empty()) {
        return {true, std::move(appid)};
      }

      // Big Picture is itself a valid nested-session target. The session
      // helper intentionally accepts `start` without an app id and keeps the
      // stream alive until the client disconnects or explicitly stops it.
      if (is_steam_big_picture_app(ctx)) {
        return {true, {}};
      }

      return {};
    }

#endif

    bool prep_cmd_undo_stops_steam(const proc::cmd_t &cmd) {
      return command_contains_steam_big_picture_close(cmd.undo_cmd) ||
             command_requests_steam_shutdown(cmd.undo_cmd);
    }

    std::string steam_launch_reference_command(const proc::ctx_t &ctx) {
      if (!ctx.detached.empty()) {
        return ctx.detached.front();
      }

      if (!ctx.cmd.empty()) {
        return ctx.cmd;
      }

      return "steam";
    }

    void ensure_steam_cleanup_undo(proc::ctx_t &ctx, const char *label) {
      if (std::any_of(ctx.prep_cmds.begin(), ctx.prep_cmds.end(), prep_cmd_undo_stops_steam)) {
        return;
      }

      auto shutdown_cmd = canonical_steam_shutdown_command(steam_launch_reference_command(ctx));
      BOOST_LOG(info) << "process: added " << label << " cleanup undo command [" << shutdown_cmd << ']';
      ctx.prep_cmds.emplace_back(""s, std::move(shutdown_cmd), false);
      ctx.prep_cmds.back().managed_steam_cleanup = true;
    }

    bool is_steam_library_app(const proc::ctx_t &ctx) {
      if (is_steam_big_picture_app(ctx)) {
        return false;
      }

      if (!ctx.steam_appid.empty() || boost::iequals(ctx.source, "steam")) {
        return true;
      }

      if (command_contains_steam_game_launch_uri(ctx.cmd) || command_contains_steam_applaunch(ctx.cmd)) {
        return true;
      }

      return std::any_of(ctx.detached.begin(), ctx.detached.end(), [](const std::string &cmd) {
        return command_contains_steam_game_launch_uri(cmd) || command_contains_steam_applaunch(cmd);
      });
    }

#ifdef __linux__
    bool context_uses_steam(const proc::ctx_t &ctx) {
      return is_steam_big_picture_app(ctx) ||
             is_steam_library_app(ctx) ||
             !steam_appid_for_context(ctx).empty();
    }

    bool isolated_session_generation_blocks_launch(
      bool session_owned_cage,
      bool generation_available
    ) {
      return session_owned_cage || generation_available;
    }

    bool isolated_session_requires_exact_generation_cleanup(
      bool session_owned_cage,
      bool has_detached_commands,
      bool has_main_command
    ) {
      return session_owned_cage || (has_detached_commands && !has_main_command);
    }

    bool unreadable_environ_latches_capture(
      int read_error,
      std::optional<uid_t> real_uid,
      uid_t own_uid,
      std::optional<bool> descends_from_polaris
    ) {
      // A privileged descendant — Steam's setuid chrome-sandbox helpers gain
      // a root real uid — keeps /proc/PID/environ root-only forever, and no
      // signal polaris may send can touch it anyway. It lives and dies with
      // the same-uid ancestors the snapshot does capture, so treating it as
      // "capture incomplete" bought no safety and wedged every desktop-Steam
      // teardown into "retaining immutable cage generation" with the next
      // launch refused until restart.
      if (read_error == EACCES && real_uid && *real_uid != own_uid) {
        return false;
      }
      return !descends_from_polaris || *descends_from_polaris;
    }

    bool unreadable_environ_capture_failure_may_retry(
      int read_error,
      std::optional<uid_t> real_uid,
      uid_t own_uid,
      std::optional<bool> descends_from_polaris
    ) {
      return unreadable_environ_latches_capture(
               read_error,
               real_uid,
               own_uid,
               descends_from_polaris
             ) &&
             descends_from_polaris.value_or(false);
    }

    bool isolated_session_cleanup_resets_router(
      bool session_owned_cage,
      bool generation_available,
      bool exact_cleanup_complete
    ) {
      return session_owned_cage && generation_available && exact_cleanup_complete;
    }

    /// A private labwc session's apps are stopped before its compositor, so the compositor stops
    /// ahead of the exact sweep, which is then a check. A Gamescope generation keeps the old order:
    /// the sweep, then the runtime, reset when the sweep found everything.
    bool isolated_session_stops_compositor_before_sweep(bool session_owned_cage, bool gamescope_runtime) {
      return session_owned_cage && !gamescope_runtime;
    }

    /**
     * The grace the exact sweep's first SIGTERM gives: the app's exit timeout, at least the two
     * seconds this path always allowed and at most 30 s. Once a private labwc session's apps were
     * stopped in order while its compositor was up, and the compositor has stopped, the sweep only
     * checks that nothing is left, and anything it still finds has no display to save to: it gets
     * the two seconds, so the check cannot hold the lifecycle lock for a second exit timeout.
     */
    std::chrono::milliseconds isolated_session_sweep_grace(
      bool compositor_stopped_first,
      bool apps_stopped_first,
      std::chrono::seconds exit_timeout
    ) {
      if (compositor_stopped_first && apps_stopped_first) {
        return 2s;
      }
      return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::clamp(exit_timeout, std::chrono::seconds(2), std::chrono::seconds(30))
      );
    }

    bool isolated_session_cleanup_clears_state(
      bool exact_cleanup_required,
      bool generation_available,
      bool exact_cleanup_complete
    ) {
      return !exact_cleanup_required || (generation_available && exact_cleanup_complete);
    }

    bool isolated_session_uses_legacy_group_termination(
      bool session_owned_cage,
      bool immediate
    ) {
      return !session_owned_cage && !immediate;
    }

    bool isolated_session_detaches_legacy_handles(bool session_owned_cage) {
      return session_owned_cage;
    }

    bool should_terminate_session_owned_steam_before_cage_stop(
      const proc::ctx_t &ctx,
      bool session_owned_cage,
      bool session_generation_available,
      bool session_owned_steam_client_active,
      bool unowned_steam_client_active,
      bool ownership_capture_complete
    ) {
      // unowned_steam_client_active is informational only: we still terminate the
      // owned set (session/gamescope-attached). Desktop Steam is left alone.
      (void) unowned_steam_client_active;
      return session_owned_cage &&
             session_generation_available &&
             context_uses_steam(ctx) &&
             session_owned_steam_client_active &&
             ownership_capture_complete;
    }

    bool proc_environ_is_gamescope_stream_attached(std::string_view environ) {
      // Gamescope attach env from session_launch_linux / polaris-gamescope.env.
      // Pressure-vessel rewrites the value to …/gamescope-socket but keeps the key.
      std::size_t start = 0;
      while (start < environ.size()) {
        const auto end = environ.find('\0', start);
        if (end == std::string_view::npos) {
          break;
        }
        const auto entry = environ.substr(start, end - start);
        if (entry.starts_with("GAMESCOPE_WAYLAND_DISPLAY="sv) &&
            entry.find("gamescope") != std::string_view::npos) {
          return true;
        }
        if (entry == "WAYLAND_DISPLAY=gamescope-0"sv) {
          return true;
        }
        start = end + 1;
      }
      return false;
    }


    // After attach-path client cleanup, gamescope may ABRT on X11 I/O when Steam
    // disconnects. Idle must stay up for portal capture on the next session.
    void ensure_idle_gamescope_alive_for_portal() {
      namespace fs = std::filesystem;
      namespace gp = stream_runtime::gamescope_process;

      const char *xdg = std::getenv("XDG_RUNTIME_DIR");
      const fs::path rt = (xdg && *xdg) ? fs::path(xdg) : fs::path("/run/user") / std::to_string(getuid());
      const auto marker_path = rt / "polaris-gamescope.pid";
      const auto socket_path = rt / "gamescope-0";
      gp::lookup_paths_t lookup;
      lookup.selected_gamescope = platf::gamescope_build::resolve_default().executable;
      if (lookup.selected_gamescope.empty()) return;

      if (const auto marker = gp::validated_marker(marker_path)) {
        if (!platf::gamescope_build::same_build(lookup.selected_gamescope, marker->executable) ||
            marker->role == "nested" || marker->role == "runtime") {
          // Owned session compositor — not the idle portal path.
          return;
        }
        if (marker->role == "idle" && gp::process_tree_owns_socket(*marker, socket_path, lookup)) {
          return;
        }
      }

      BOOST_LOG(info) << "process: idle gamescope not healthy after session client cleanup; restarting unit"sv;
      (void) std::system(
        "systemctl --user start polaris-portal-dbus.service "
        "polaris-portal-gamescope.service polaris-portal.service 2>/dev/null"
      );
      // Hjem units live under ~/.config/systemd/user (higher priority than
      // mask --runtime). Clear user.control mask so start can succeed.
      (void) std::system(
        "rt=\"${XDG_RUNTIME_DIR:-/run/user/$(id -u)}\"; "
        "rm -f \"$rt/systemd/user.control/polaris-gamescope-idle.service\" "
        "\"$rt/systemd/user/polaris-gamescope-idle.service\"; "
        "systemctl --user daemon-reload 2>/dev/null; "
        "systemctl --user unmask --runtime polaris-gamescope-idle.service 2>/dev/null; "
        "systemctl --user reset-failed polaris-gamescope-idle.service 2>/dev/null; "
        "systemctl --user restart polaris-gamescope-idle.service 2>/dev/null || "
        "systemctl --user start polaris-gamescope-idle.service 2>/dev/null"
      );
    }

#ifdef POLARIS_TESTS
    thread_local pid_t forced_pidfd_open_failure_pid = -1;
    thread_local pid_t forced_pidfd_open_esrch_pid = -1;
    thread_local int forced_pidfd_open_esrch_failures_remaining = 0;
    thread_local std::atomic<bool> *pidfd_wait_entered_for_tests = nullptr;
    thread_local bool forced_steam_ownership_descendants_only = false;
    thread_local std::set<pid_t> forced_steam_ownership_test_pids;
#endif

    std::optional<pidfd_handle_t> open_process_pidfd(pid_t pid, int &open_error) {
#ifdef POLARIS_TESTS
      if (pid == forced_pidfd_open_esrch_pid && forced_pidfd_open_esrch_failures_remaining != 0) {
        if (forced_pidfd_open_esrch_failures_remaining > 0) {
          --forced_pidfd_open_esrch_failures_remaining;
        }
        open_error = ESRCH;
        return std::nullopt;
      }
      if (pid == forced_pidfd_open_failure_pid) {
        open_error = EACCES;
        return std::nullopt;
      }
#endif
      const auto fd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
      if (fd < 0) {
        open_error = errno;
        return std::nullopt;
      }
      open_error = 0;
      return pidfd_handle_t {pid, fd};
    }

#ifdef POLARIS_TESTS
    thread_local int forced_pidfd_zero_poll_interruptions = 0;
    thread_local std::chrono::milliseconds forced_pidfd_zero_poll_interruption_delay {0};
#endif

    int poll_pidfd_now(pollfd &descriptor) {
#ifdef POLARIS_TESTS
      if (forced_pidfd_zero_poll_interruptions > 0) {
        --forced_pidfd_zero_poll_interruptions;
        std::this_thread::sleep_for(forced_pidfd_zero_poll_interruption_delay);
        errno = EINTR;
        return -1;
      }
#endif
      return poll(&descriptor, 1, 0);
    }

    bool pidfd_has_exited(const pidfd_handle_t &handle) {
      pollfd descriptor {handle.fd, POLLIN, 0};
      const int result = poll_pidfd_now(descriptor);
      return result == 1 && (descriptor.revents & POLLIN) != 0;
    }

    /// Wait for every handle to exit, or with @p include for only the handles it takes.
    bool wait_for_pidfds_exit(
      const std::vector<pidfd_handle_t> &handles,
      std::chrono::milliseconds timeout,
      const std::function<bool(const pidfd_handle_t &)> &include = {}
    ) {
      const auto deadline = std::chrono::steady_clock::now() + timeout;
      for (;;) {
        std::vector<pollfd> pending;
        for (const auto &handle : handles) {
          if ((!include || include(handle)) && !pidfd_has_exited(handle)) {
            pending.emplace_back(pollfd {handle.fd, POLLIN, 0});
          }
        }
        if (pending.empty()) {
          return true;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
          return false;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto timeout_ms = static_cast<int>(std::max<std::int64_t>(1, remaining.count()));
#ifdef POLARIS_TESTS
        if (pidfd_wait_entered_for_tests != nullptr) {
          pidfd_wait_entered_for_tests->store(true, std::memory_order_release);
        }
#endif
        const int result = poll(pending.data(), pending.size(), timeout_ms);
        if (result < 0) {
          if (errno == EINTR) {
            continue;
          }
          return false;
        }
        if (result == 0) {
          return false;
        }
      }
    }

    bool send_pidfd_signal(const pidfd_handle_t &handle, int signal_number) {
      if (pidfd_has_exited(handle)) {
        return true;
      }
      if (syscall(SYS_pidfd_send_signal, handle.fd, signal_number, nullptr, 0) == 0) {
        return true;
      }
      return errno == ESRCH;
    }

    bool terminate_pidfds(
      std::vector<pidfd_handle_t> &handles,
      std::chrono::milliseconds graceful_timeout,
      std::chrono::milliseconds kill_timeout,
      std::string_view label
    ) {
      for (const auto &handle : handles) {
        if (!send_pidfd_signal(handle, SIGTERM)) {
          BOOST_LOG(warning) << "process: pidfd SIGTERM failed for "sv << label
                             << " pid="sv << handle.pid << " error="sv << std::strerror(errno);
        }
      }
      if (wait_for_pidfds_exit(handles, graceful_timeout)) {
        return true;
      }

      BOOST_LOG(warning) << "process: "sv << label
                         << " did not exit after pidfd SIGTERM; sending PID-bound SIGKILL"sv;
      for (const auto &handle : handles) {
        if (!send_pidfd_signal(handle, SIGKILL)) {
          BOOST_LOG(warning) << "process: pidfd SIGKILL failed for "sv << label
                             << " pid="sv << handle.pid << " error="sv << std::strerror(errno);
        }
      }
      return wait_for_pidfds_exit(handles, kill_timeout);
    }

    bool reap_exited_direct_children(
      const std::vector<pidfd_handle_t> &handles,
      std::string_view label
    ) {
      bool complete = true;
      for (const auto &handle : handles) {
        siginfo_t child_info {};
        int result;
        do {
          result = waitid(P_PIDFD, static_cast<id_t>(handle.fd), &child_info, WEXITED | WNOHANG);
        } while (result < 0 && errno == EINTR);

        if (result == 0 && child_info.si_pid != 0) {
          BOOST_LOG(info) << "process: reaped direct child for "sv << label
                          << " pid="sv << handle.pid;
          continue;
        }
        if (result < 0 && errno == ECHILD) {
          // Non-child descendants are reaped by their actual parent. ECHILD also
          // covers a direct child already consumed by another SIGCHLD owner.
          continue;
        }

        complete = false;
        if (result == 0) {
          BOOST_LOG(warning) << "process: pidfd reported exit but direct child was not waitable for "sv
                             << label << " pid="sv << handle.pid;
        } else {
          BOOST_LOG(warning) << "process: waitid(P_PIDFD) failed while reaping "sv << label
                             << " pid="sv << handle.pid << " error="sv << std::strerror(errno);
        }
      }
      return complete;
    }

    bool reap_tracked_detached_children(
      std::vector<pidfd_handle_t> &handles,
      std::string_view label,
      bool require_exit
    ) {
      bool complete = true;
      for (auto it = handles.begin(); it != handles.end();) {
        siginfo_t child_info {};
        int result;
        do {
          result = waitid(P_PIDFD, static_cast<id_t>(it->fd), &child_info, WEXITED | WNOHANG);
        } while (result < 0 && errno == EINTR);

        if (result == 0 && child_info.si_pid != 0) {
          BOOST_LOG(info) << "process: reaped tracked detached direct child for "sv << label
                          << " pid="sv << it->pid;
          it = handles.erase(it);
          continue;
        }
        if (result < 0 && errno == ECHILD) {
          // The exact child was already consumed by another SIGCHLD owner.
          it = handles.erase(it);
          continue;
        }
        if (result == 0) {
          if (require_exit) {
            complete = false;
            BOOST_LOG(warning) << "process: tracked detached direct child was not waitable after termination for "sv
                               << label << " pid="sv << it->pid;
          }
          ++it;
          continue;
        }

        complete = false;
        BOOST_LOG(warning) << "process: waitid(P_PIDFD) failed for tracked detached child "sv
                           << label << " pid="sv << it->pid << " error="sv << std::strerror(errno);
        ++it;
      }
      return complete;
    }

    bool proc_pid_dir_name(std::string_view name) {
      return !name.empty() && std::all_of(name.begin(), name.end(), [](char ch) {
        return std::isdigit(static_cast<unsigned char>(ch));
      });
    }

    struct proc_file_read_result_t {
      std::string bytes;
      int error = 0;

      bool ok() const {
        return error == 0;
      }
    };

    proc_file_read_result_t read_proc_status_file_result(pid_t pid, std::string_view name) {
      const auto path = "/proc/" + std::to_string(pid) + "/" + std::string {name};
      const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        return {{}, errno};
      }
      auto close_fd = util::fail_guard([fd]() {
        close(fd);
      });

      std::string bytes;
      char chunk[4096];
      for (;;) {
        const auto bytes_read = read(fd, chunk, sizeof(chunk));
        if (bytes_read > 0) {
          bytes.append(chunk, static_cast<std::size_t>(bytes_read));
          continue;
        }
        if (bytes_read == 0) {
          return {std::move(bytes), 0};
        }
        const int error = errno;
        if (error == EINTR) {
          continue;
        }
        return {{}, error};
      }
    }

    std::string read_proc_status_file(pid_t pid, std::string_view name) {
      return read_proc_status_file_result(pid, name).bytes;
    }

    bool process_vanished_during_proc_read(int error) {
      return error == ENOENT || error == ESRCH;
    }

    std::string proc_argv0_from_cmdline(std::string_view cmdline) {
      const auto end = cmdline.find('\0');
      return boost::to_lower_copy(std::string {cmdline.substr(0, end)});
    }

    std::string basename_from_path(std::string_view path) {
      auto value = std::string {path};
      if (const auto slash = value.find_last_of('/'); slash != std::string::npos) {
        value = value.substr(slash + 1);
      }
      return value;
    }

    bool path_has_suffix(std::string_view value, std::string_view suffix) {
      return value.size() >= suffix.size() &&
             value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    bool is_desktop_steam_client_process(std::string_view comm, std::string_view argv0_path) {
      const auto argv0 = basename_from_path(argv0_path);
      return comm == "steam" ||
             comm == "steamwebhelper" ||
             argv0 == "steam" ||
             argv0 == "steam.sh" ||
             argv0 == "steamwebhelper" ||
             path_has_suffix(argv0_path, "/steam.sh") ||
             path_has_suffix(argv0_path, "/steamwebhelper") ||
             path_has_suffix(argv0_path, "/ubuntu12_32/steam");
    }

    bool is_transient_steam_client_cmdline(std::string_view cmdline) {
      const auto lower_cmdline = boost::to_lower_copy(std::string {cmdline});
      // SteamRT3 keeps -srt-logger-opened on the persistent client, including
      // SteamOS Desktop autostart. It does not identify a transient launcher.
      return lower_cmdline.find("-shutdown") != std::string::npos ||
             lower_cmdline.find("-child-update-ui") != std::string::npos;
    }

    bool proc_status_is_zombie(std::string_view status) {
      for (size_t index = 0; index + 5 < status.size(); ++index) {
        if (static_cast<unsigned char>(status[index]) != 83 ||
            static_cast<unsigned char>(status[index + 1]) != 116 ||
            static_cast<unsigned char>(status[index + 2]) != 97 ||
            static_cast<unsigned char>(status[index + 3]) != 116 ||
            static_cast<unsigned char>(status[index + 4]) != 101 ||
            static_cast<unsigned char>(status[index + 5]) != 58) {
          continue;
        }

        auto value_pos = index + 6;
        while (value_pos < status.size() && std::isspace(static_cast<unsigned char>(status[value_pos]))) {
          ++value_pos;
        }

        return value_pos < status.size() && status[value_pos] == static_cast<char>(90);
      }

      return false;
    }

    std::optional<uid_t> proc_status_real_uid(std::string_view status) {
      const auto label = status.find("Uid:");
      if (label == std::string_view::npos) {
        return std::nullopt;
      }
      auto pos = label + 4;
      while (pos < status.size() && std::isspace(static_cast<unsigned char>(status[pos]))) {
        ++pos;
      }
      uid_t uid = 0;
      bool any_digit = false;
      while (pos < status.size() && std::isdigit(static_cast<unsigned char>(status[pos]))) {
        uid = uid * 10 + static_cast<uid_t>(status[pos] - '0');
        any_digit = true;
        ++pos;
      }
      if (!any_digit) {
        return std::nullopt;
      }
      return uid;
    }

    bool is_active_steam_shutdown_ownership_process(
      std::string_view comm,
      std::string_view argv0_path,
      std::string_view cmdline,
      std::string_view status
    ) {
      const auto effective_argv0 = argv0_path.empty() ? proc_argv0_from_cmdline(cmdline) : std::string {argv0_path};
      return is_desktop_steam_client_process(comm, effective_argv0) &&
             !proc_status_is_zombie(status);
    }

    enum class steam_client_process_role_e {
      native_root,
      launcher_root,
      helper,
    };

    steam_client_process_role_e steam_client_process_role(std::string_view comm, std::string_view argv0_path) {
      const auto argv0 = basename_from_path(argv0_path);
      if (path_has_suffix(argv0_path, "/ubuntu12_32/steam")) {
        return steam_client_process_role_e::native_root;
      }
      if (comm == "steam" ||
          argv0 == "steam" ||
          argv0 == "steam.sh" ||
          path_has_suffix(argv0_path, "/steam.sh")) {
        return steam_client_process_role_e::launcher_root;
      }
      return steam_client_process_role_e::helper;
    }

#ifdef POLARIS_TESTS
    bool steam_shutdown_process_is_unowned_active(
      std::string_view comm,
      std::string_view argv0_path,
      std::string_view cmdline,
      std::string_view status,
      std::string_view environ,
      std::string_view session_instance_id
    ) {
      return is_active_steam_shutdown_ownership_process(comm, argv0_path, cmdline, status) &&
             !proc_environ_matches_isolated_session(environ, session_instance_id);
    }
#endif

    std::optional<std::uint64_t> proc_start_time_from_stat(std::string_view stat) {
      const auto comm_end = stat.rfind(')');
      if (comm_end == std::string_view::npos || comm_end + 1 >= stat.size()) {
        return std::nullopt;
      }

      std::istringstream fields(std::string {stat.substr(comm_end + 1)});
      std::string token;
      if (!(fields >> token)) {
        return std::nullopt;
      }
      for (int field = 4; field <= 21; ++field) {
        if (!(fields >> token)) {
          return std::nullopt;
        }
      }
      std::uint64_t start_time = 0;
      if (!(fields >> start_time)) {
        return std::nullopt;
      }
      return start_time;
    }

    std::optional<std::uint64_t> proc_start_time_ticks(pid_t pid) {
      return proc_start_time_from_stat(read_proc_status_file(pid, "stat"));
    }

    std::optional<pid_t> proc_parent_pid_from_stat(std::string_view stat) {
      const auto comm_end = stat.rfind(')');
      if (comm_end == std::string_view::npos || comm_end + 1 >= stat.size()) {
        return std::nullopt;
      }
      std::istringstream fields(std::string {stat.substr(comm_end + 1)});
      std::string state;
      pid_t parent_pid = -1;
      if (!(fields >> state >> parent_pid) || parent_pid < 0) {
        return std::nullopt;
      }
      return parent_pid;
    }

    struct proc_group_session_t {
      pid_t process_group;
      pid_t session;
    };

    std::optional<proc_group_session_t> proc_group_session_from_stat(std::string_view stat) {
      const auto comm_end = stat.rfind(')');
      if (comm_end == std::string_view::npos || comm_end + 1 >= stat.size()) {
        return std::nullopt;
      }
      std::istringstream fields(std::string {stat.substr(comm_end + 1)});
      std::string state;
      pid_t parent_pid = -1;
      proc_group_session_t result {};
      // Init's group/session can be 1 inside a PID namespace. This is readable
      // membership, not cleanup authority; callers still require an exact
      // credentialed leader and membership in its authorized freeze set.
      if (!(fields >> state >> parent_pid >> result.process_group >> result.session) ||
          result.process_group <= 0 || result.session <= 0) {
        return std::nullopt;
      }
      return result;
    }

#ifdef POLARIS_TESTS
    thread_local pid_t forced_proc_ancestry_unknown_pid = -1;
#endif

    std::optional<bool> proc_pid_descends_from(pid_t pid, pid_t ancestor_pid) {
      std::set<pid_t> visited;
      auto current = pid;
      while (current > 1) {
        if (!visited.insert(current).second) {
          return std::nullopt;
        }
#ifdef POLARIS_TESTS
        if (current == forced_proc_ancestry_unknown_pid) {
          return std::nullopt;
        }
#endif
        const auto parent = proc_parent_pid_from_stat(read_proc_status_file(current, "stat"));
        if (!parent) {
          return std::nullopt;
        }
        if (*parent == ancestor_pid) {
          return true;
        }
        current = *parent;
      }
      return false;
    }

    bool steam_pidfd_capture_identity_matches(
      const std::optional<std::uint64_t> &before,
      const std::optional<std::uint64_t> &after
    ) {
      return before && after && *before == *after;
    }

    /// A live process that kept the exact capture from completing, and why.
    struct unattributed_process_t {
      pid_t pid = -1;
      std::string reason;
    };

    /// A process carrying the token outside the fence's session cgroup, and where it is.
    struct outside_session_process_t {
      pid_t pid = -1;
      std::optional<std::uint64_t> start_time;  ///< with the pid, which process it is
      std::string cgroup;
    };

    struct isolated_session_process_snapshot_t {
      std::vector<pidfd_handle_t> owned;
      std::vector<pidfd_handle_t> ambiguous;
      /// The outer bwraps and sandbox inits of live Flatpak instances that descend from Polaris. Their
      /// environ reads as zero bytes for as long as they live, so the token cannot name them, and
      /// they are accounted for by Flatpak's own record rather than held as ambiguous. They are never
      /// sent SIGTERM: they exit with the app inside them.
      std::vector<pidfd_handle_t> flatpak_sandboxes;
      /// What kept the capture from completing, so the log can name it.
      std::vector<unattributed_process_t> unattributed;
      /// Processes carrying the token outside the fence's session cgroup, which are not the session's.
      std::vector<outside_session_process_t> outside_session_cgroup;
      bool capture_complete = true;
      bool retryable_capture_failure = false;
      bool hard_capture_failure = false;

      void note_unattributed(pid_t pid, std::string_view reason) {
        if (pid > 0) {
          unattributed.push_back({pid, std::string {reason}});
        }
      }

      void mark_retryable_failure(pid_t pid = -1, std::string_view reason = {}) {
        note_unattributed(pid, reason);
        capture_complete = false;
        if (!hard_capture_failure) {
          retryable_capture_failure = true;
        }
      }

      void mark_hard_failure(pid_t pid = -1, std::string_view reason = {}) {
        note_unattributed(pid, reason);
        capture_complete = false;
        retryable_capture_failure = false;
        hard_capture_failure = true;
      }

      bool may_retry() const {
        return !capture_complete && retryable_capture_failure && !hard_capture_failure;
      }
    };

#ifdef POLARIS_TESTS
    thread_local pid_t forced_isolated_session_capture_failure_pid = -1;
    thread_local bool forced_proc_directory_enumeration_error = false;
    thread_local pid_t forced_proc_directory_error_after_capture_pid = -1;
    thread_local pid_t forced_reused_exact_generation_pid = -1;
    thread_local pid_t forced_missing_post_capture_identity_pid = -1;
    thread_local int forced_missing_post_capture_identity_failures_remaining = 0;
    thread_local pid_t forced_live_post_capture_ambiguity_pid = -1;
    thread_local bool forced_live_post_capture_token_hidden = false;
    thread_local pid_t forced_unreadable_environ_pid = -1;
    thread_local int forced_unreadable_environ_failures_remaining = 0;
    thread_local bool forced_unreadable_environ_token_hidden = false;
    thread_local pid_t forced_pre_capture_identity_read_error_pid = -1;
    thread_local pid_t forced_owned_token_hidden_after_capture_pid = -1;
    thread_local bool forced_owned_token_hidden_after_capture = false;
    thread_local int *exact_generation_capture_attempt_counter_for_tests = nullptr;
    thread_local pid_t forced_reused_gamescope_attached_pid = -1;
    thread_local pid_t forced_unreadable_gamescope_attached_pid = -1;
    thread_local pid_t forced_empty_isolated_session_environ_pid = -1;
    thread_local int forced_empty_isolated_session_environ_failures_remaining = 0;
    thread_local pid_t forced_steam_ownership_capture_failure_pid = -1;
    /// Pids a test's snapshot treats as the bwraps of a live Flatpak instance, which it cannot
    /// make: a live instance needs a systemd scope of its own.
    thread_local const std::set<pid_t> *forced_flatpak_sandbox_pids_for_tests = nullptr;
    /// A pid a fenced snapshot counts as inside the fence, so a test can stand one process inside a
    /// session cgroup no real process is in, beside one outside it, whatever cgroup the test runs in.
    thread_local pid_t forced_session_cgroup_member_pid = -1;
#endif

    std::filesystem::path private_session_runtime_dir();

    dirent *read_next_proc_entry(DIR *directory) {
      errno = 0;
#ifdef POLARIS_TESTS
      if (forced_proc_directory_enumeration_error) {
        forced_proc_directory_enumeration_error = false;
        errno = EIO;
        return nullptr;
      }
#endif
      return readdir(directory);
    }

    /**
     * Whether a process the token names is the session's. Unfenced, the token alone decides. With a
     * session cgroup (an Epic private session's, Polaris's own), the process must also be inside it:
     * after the compositor stops, the supervisor tree is gone and its cgroup is what remains of the
     * session's membership. An unread cgroup is never inside.
     */
    bool isolated_session_cgroup_member(
      const proc_file_read_result_t &cgroup,
      const std::optional<std::string> &session_cgroup
    ) {
      return !session_cgroup || (cgroup.ok() && private_app_stop::in_session_cgroup(
        flatpak_session_instances::cgroup_from_proc(cgroup.bytes), *session_cgroup));
    }

    /**
     * An Epic private session's membership fence: Polaris's own cgroup, which pinning proved its
     * supervisor and compositor share. Unreadable, or the root, it contains nothing.
     */
    std::string epic_private_session_cgroup() {
      const auto own = read_proc_status_file_result(getpid(), "cgroup");
      auto group = own.ok() ? flatpak_session_instances::cgroup_from_proc(own.bytes) : std::string {};
      return group == "/" ? std::string {} : group;
    }

    isolated_session_process_snapshot_t isolated_session_process_snapshot(
      std::string_view session_instance_id,
      const std::optional<std::string> &session_cgroup = std::nullopt
    ) {
      isolated_session_process_snapshot_t snapshot;
#ifdef POLARIS_TESTS
      if (exact_generation_capture_attempt_counter_for_tests != nullptr) {
        ++*exact_generation_capture_attempt_counter_for_tests;
      }
#endif
      if (session_instance_id.empty()) {
        snapshot.mark_hard_failure();
        return snapshot;
      }

      DIR *dir = opendir("/proc");
      if (!dir) {
        snapshot.mark_hard_failure();
        return snapshot;
      }

      // Read once, and only when a zero-byte environ asks for it.
      std::optional<std::vector<flatpak_session_instances::instance_t>> flatpak_records;
      const auto is_recorded_flatpak_sandbox = [&flatpak_records](pid_t pid) {
#ifdef POLARIS_TESTS
        if (forced_flatpak_sandbox_pids_for_tests != nullptr && forced_flatpak_sandbox_pids_for_tests->contains(pid)) {
          return true;
        }
#endif
        if (!flatpak_records) {
          flatpak_records = flatpak_session_instances::read_live_instances(
                              private_session_runtime_dir(),
                              flatpak_session_instances::live_proc_reader()
          )
                              .live;
        }
        const auto start = proc_start_time_ticks(pid);
        return start && flatpak_session_instances::is_instance_bwrap({pid, *start}, *flatpak_records);
      };

      for (;;) {
        auto *entry = read_next_proc_entry(dir);
        if (entry == nullptr) {
          if (errno != 0) {
            snapshot.mark_hard_failure();
          }
          break;
        }
        const std::string name = entry->d_name;
        if (!proc_pid_dir_name(name)) {
          continue;
        }
        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid <= 1 || pid == getpid()) {
          continue;
        }

        auto environ_before = read_proc_status_file_result(pid, "environ");
#ifdef POLARIS_TESTS
        if (pid == forced_empty_isolated_session_environ_pid &&
            forced_empty_isolated_session_environ_failures_remaining != 0) {
          environ_before = {{}, 0};
          if (forced_empty_isolated_session_environ_failures_remaining > 0) {
            --forced_empty_isolated_session_environ_failures_remaining;
          }
        }
        if (pid == forced_unreadable_environ_pid &&
            forced_unreadable_environ_failures_remaining != 0) {
          environ_before = {{}, EACCES};
          if (forced_unreadable_environ_failures_remaining > 0) {
            --forced_unreadable_environ_failures_remaining;
            if (forced_unreadable_environ_failures_remaining == 0) {
              forced_unreadable_environ_token_hidden = true;
            }
          }
        }
#endif
        // A live process can expose a successful zero-byte environ read while
        // exec replaces its address space. Treat a known Polaris descendant as
        // ambiguous rather than silently concluding that no exact-generation
        // process remains.
        const bool transiently_empty_environ =
          environ_before.ok() && environ_before.bytes.empty();
        if (!environ_before.ok() || transiently_empty_environ) {
          const int environ_error = transiently_empty_environ ? EAGAIN :
            environ_before.error;
          const auto status = read_proc_status_file(pid, "status");
          if (process_vanished_during_proc_read(environ_error) ||
              proc_status_is_zombie(status)) {
            continue;
          }
          const auto real_uid = proc_status_real_uid(status);
          const auto descends_from_polaris = proc_pid_descends_from(pid, getpid());
          // Flatpak's outer bwrap and its sandbox's init read as zero bytes for as long as they
          // live, not just while an exec is in progress. A bwrap Flatpak records for a live instance
          // is accounted for by that record, rather than holding the capture as ambiguous until it
          // fails.
          if (transiently_empty_environ && descends_from_polaris && *descends_from_polaris &&
              is_recorded_flatpak_sandbox(pid)) {
            int open_error = 0;
            if (auto sandbox = open_process_pidfd(pid, open_error)) {
              if (!pidfd_has_exited(*sandbox)) {
                snapshot.flatpak_sandboxes.emplace_back(std::move(*sandbox));
              }
            } else if (!process_vanished_during_proc_read(open_error)) {
              snapshot.mark_hard_failure(pid, "the pidfd of a Flatpak sandbox process could not be opened");
            }
            continue;
          }
          const auto environ_reason = transiently_empty_environ ?
                                        std::string {"zero-byte environ"} :
                                        "environ unreadable: " + std::string {std::strerror(environ_error)};
          if (unreadable_environ_latches_capture(
                environ_error,
                real_uid,
                getuid(),
                descends_from_polaris
              )) {
            if (unreadable_environ_capture_failure_may_retry(
                  environ_error,
                  real_uid,
                  getuid(),
                  descends_from_polaris
                )) {
              int open_error = 0;
              auto ambiguous = open_process_pidfd(pid, open_error);
              if (!ambiguous) {
                if (process_vanished_during_proc_read(open_error)) {
                  snapshot.mark_retryable_failure();
                } else {
                  snapshot.mark_hard_failure(pid, environ_reason + ", and its pidfd could not be opened");
                }
              } else {
                snapshot.mark_retryable_failure(pid, environ_reason);
                if (!pidfd_has_exited(*ambiguous)) {
                  snapshot.ambiguous.emplace_back(std::move(*ambiguous));
                }
              }
            } else {
              snapshot.mark_hard_failure(pid, environ_reason + ", and its ancestry is unknown");
            }
          }
          continue;
        }
        bool environment_before_matches = proc_environ_matches_isolated_session(
          environ_before.bytes,
          session_instance_id
        );
#ifdef POLARIS_TESTS
        if ((pid == forced_live_post_capture_ambiguity_pid && forced_live_post_capture_token_hidden) ||
            (pid == forced_unreadable_environ_pid && forced_unreadable_environ_token_hidden) ||
            (pid == forced_owned_token_hidden_after_capture_pid && forced_owned_token_hidden_after_capture)) {
          environment_before_matches = false;
        }
#endif
        if (!environment_before_matches) {
          continue;
        }
        auto cgroup_before = session_cgroup ? read_proc_status_file_result(pid, "cgroup") : proc_file_read_result_t {};
#ifdef POLARIS_TESTS
        const bool forced_session_cgroup_member = session_cgroup && pid == forced_session_cgroup_member_pid && cgroup_before.ok();
        const auto real_cgroup_before = cgroup_before;
        if (forced_session_cgroup_member) {
          cgroup_before.bytes = "0::" + *session_cgroup + '\n';
        }
#endif
        if (session_cgroup && !cgroup_before.ok()) {
          if (process_vanished_during_proc_read(cgroup_before.error)) {
            snapshot.mark_retryable_failure();
          } else {
            snapshot.mark_hard_failure(pid, "its cgroup could not be read");
          }
          continue;
        }
        if (!isolated_session_cgroup_member(cgroup_before, session_cgroup)) {
          // Handed the token, but outside the session: never captured, never signalled.
          snapshot.outside_session_cgroup.push_back({pid, proc_start_time_ticks(pid), flatpak_session_instances::cgroup_from_proc(cgroup_before.bytes)});
          continue;
        }
#ifdef POLARIS_TESTS
        if (forced_session_cgroup_member) {
          // Placed in the fence for membership only: the capture's bookend compares its real reads.
          cgroup_before = real_cgroup_before;
        }
        if (pid == forced_isolated_session_capture_failure_pid) {
          snapshot.mark_hard_failure();
          continue;
        }
#endif
        auto identity_before_result = read_proc_status_file_result(pid, "stat");
#ifdef POLARIS_TESTS
        if (pid == forced_pre_capture_identity_read_error_pid) {
          identity_before_result = {{}, EACCES};
        }
#endif
        if (!identity_before_result.ok()) {
          if (process_vanished_during_proc_read(identity_before_result.error)) {
            snapshot.mark_retryable_failure();
          } else {
            snapshot.mark_hard_failure(pid, "its stat could not be read");
          }
          continue;
        }
        const auto identity_before = proc_start_time_from_stat(identity_before_result.bytes);
        if (!identity_before) {
          snapshot.mark_hard_failure(pid, "its stat holds no start time");
          continue;
        }

        int open_error = 0;
        auto handle = open_process_pidfd(pid, open_error);
        if (!handle) {
          if (open_error == ESRCH) {
            snapshot.mark_retryable_failure();
          } else {
            snapshot.mark_hard_failure(pid, "its pidfd could not be opened: " + std::string {std::strerror(open_error)});
          }
          continue;
        }

        const auto environ_after = read_proc_status_file_result(pid, "environ");
        auto identity_after = proc_start_time_ticks(pid);
#ifdef POLARIS_TESTS
        const bool force_missing_post_capture_identity =
          pid == forced_missing_post_capture_identity_pid &&
          forced_missing_post_capture_identity_failures_remaining != 0;
        if (force_missing_post_capture_identity) {
          identity_after.reset();
          if (forced_missing_post_capture_identity_failures_remaining > 0) {
            --forced_missing_post_capture_identity_failures_remaining;
          }
        }
        if (pid == forced_reused_exact_generation_pid && identity_after) {
          ++*identity_after;
        }
#endif
        const bool identity_matches = steam_pidfd_capture_identity_matches(identity_before, identity_after);
        bool environment_matches = environ_after.ok() &&
                                   proc_environ_matches_isolated_session(
                                     environ_after.bytes,
                                     session_instance_id
                                   );
        if (session_cgroup) {
          // The fence is part of the capture's identity: a process that moved while it was captured
          // is no longer known to be the session's.
          const auto cgroup_after = read_proc_status_file_result(pid, "cgroup");
          environment_matches = environment_matches && cgroup_after.ok() && cgroup_after.bytes == cgroup_before.bytes;
        }
#ifdef POLARIS_TESTS
        if (pid == forced_live_post_capture_ambiguity_pid && !forced_live_post_capture_token_hidden) {
          environment_matches = false;
          forced_live_post_capture_token_hidden = true;
        }
#endif
        if (!identity_matches || !environment_matches) {
          bool captured_process_exited = pidfd_has_exited(*handle);
#ifdef POLARIS_TESTS
          if (pid == forced_reused_exact_generation_pid || force_missing_post_capture_identity) {
            captured_process_exited = true;
          }
#endif
          const bool replacement_may_be_exact_generation =
            !identity_matches && (!environ_after.ok() || environment_matches);
          if (!captured_process_exited) {
            snapshot.mark_hard_failure(pid, "it changed while it was captured");
          } else if (replacement_may_be_exact_generation) {
            snapshot.mark_retryable_failure();
          }
          continue;
        }
        snapshot.owned.emplace_back(std::move(*handle));
#ifdef POLARIS_TESTS
        if (pid == forced_owned_token_hidden_after_capture_pid) {
          forced_owned_token_hidden_after_capture = true;
        }
        if (pid == forced_proc_directory_error_after_capture_pid) {
          forced_proc_directory_enumeration_error = true;
        }
#endif
      }

      closedir(dir);
      return snapshot;
    }

    isolated_session_process_snapshot_t isolated_session_process_snapshot_after_quiescence(
      std::string_view session_instance_id,
      std::string_view reason,
      const std::optional<std::string> &session_cgroup = std::nullopt
    ) {
      constexpr int max_attempts = 4;
      constexpr auto retry_delay = 50ms;
      std::vector<pidfd_handle_t> retained_owned;
      std::vector<pidfd_handle_t> unresolved_ambiguous;
      for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        auto snapshot = isolated_session_process_snapshot(session_instance_id, session_cgroup);
        for (auto &owned : retained_owned) {
          if (pidfd_has_exited(owned)) {
            continue;
          }
          const bool recaptured = std::any_of(
            snapshot.owned.begin(),
            snapshot.owned.end(),
            [&owned](const auto &current) {
              return current.pid == owned.pid && !pidfd_has_exited(current);
            }
          );
          if (!recaptured) {
            snapshot.owned.emplace_back(std::move(owned));
          }
        }
        retained_owned.clear();
        for (auto &ambiguous : unresolved_ambiguous) {
          if (pidfd_has_exited(ambiguous)) {
            continue;
          }
          const bool now_captured = std::any_of(
            snapshot.owned.begin(),
            snapshot.owned.end(),
            [&ambiguous](const auto &owned) {
              return owned.pid == ambiguous.pid && !pidfd_has_exited(owned);
            }
          );
          if (!now_captured) {
            snapshot.mark_hard_failure(ambiguous.pid, "it was still ambiguous on the next attempt");
          }
        }
        unresolved_ambiguous.clear();
        if (!snapshot.hard_capture_failure) {
          for (auto &ambiguous : snapshot.ambiguous) {
            if (!pidfd_has_exited(ambiguous)) {
              unresolved_ambiguous.emplace_back(std::move(ambiguous));
            }
          }
        }
        if (snapshot.capture_complete || !snapshot.may_retry()) {
          return snapshot;
        }
        if (attempt == max_attempts) {
          BOOST_LOG(warning) << "process: exact-generation capture exhausted "sv << max_attempts
                             << " transient attempt(s); failing closed "sv << reason;
          snapshot.mark_hard_failure();
          return snapshot;
        }
        for (auto &owned : snapshot.owned) {
          if (!pidfd_has_exited(owned)) {
            retained_owned.emplace_back(std::move(owned));
          }
        }
        BOOST_LOG(info) << "process: retrying transient exact-generation capture (attempt "sv
                        << (attempt + 1) << '/' << max_attempts << ") "sv << reason;
        std::this_thread::sleep_for(retry_delay);
      }
      isolated_session_process_snapshot_t exhausted;
      exhausted.mark_hard_failure();
      return exhausted;
    }

    /// What the exact sweep found, for the fact the last ended session keeps.
    struct isolated_sweep_report_t {
      bool capture_complete = true;
      bool terminated_any = false;  ///< it found live processes of the generation and signalled them
      bool sandboxes_remained = false;  ///< Flatpak sandbox processes of the generation were live
      int unattributed = 0;  ///< processes that kept its capture from completing
      int outside_session_cgroup = 0;  ///< token bearers its fence left running outside the session's cgroup
    };

    /// Pid and start time: one process, however many of a sweep's snapshots see it.
    using outside_session_reported_t = std::set<std::pair<pid_t, std::optional<std::uint64_t>>>;

    /**
     * Name each token bearer a snapshot's fence left outside the session, once per sweep. It is
     * left running, so this line is its only record, and it is written whichever way the sweep ends.
     */
    void log_outside_session_processes(
      const isolated_session_process_snapshot_t &snapshot,
      outside_session_reported_t &reported,
      std::string_view reason
    ) {
      for (const auto &outside : snapshot.outside_session_cgroup) {
        if (!reported.insert({outside.pid, outside.start_time}).second) {
          continue;
        }
        BOOST_LOG(warning) << "process: left pid="sv << outside.pid << " running: it carries the session token outside the session's cgroup ("sv
                           << outside.cgroup << ") "sv << reason;
      }
    }

    /// Name each process that kept the capture from completing, once, with its comm and parent.
    int log_unattributed_processes(const isolated_session_process_snapshot_t &snapshot, std::string_view reason) {
      std::set<pid_t> logged;
      for (const auto &process : snapshot.unattributed) {
        if (!logged.insert(process.pid).second) {
          continue;
        }
        auto comm = read_proc_status_file(process.pid, "comm");
        boost::trim(comm);
        const auto parent = proc_parent_pid_from_stat(read_proc_status_file(process.pid, "stat"));
        BOOST_LOG(warning) << "process: exact-generation capture could not attribute pid="sv << process.pid << " comm="sv
                           << (comm.empty() ? "?"s : comm) << " ppid="sv << (parent ? std::to_string(*parent) : "?"s)
                           << ": "sv << process.reason << ' ' << reason;
      }
      return static_cast<int>(logged.size());
    }

    // graceful_timeout is how long the first SIGTERM pass waits before SIGKILL; an emulator
    // writing its save on exit needs the app's own exit timeout here, not the two seconds the
    // second pass keeps for whatever the first one left behind.
    bool terminate_isolated_session_processes(
      std::string_view session_instance_id,
      std::string_view reason,
      std::vector<pidfd_handle_t> *tracked_detached_children = nullptr,
      std::chrono::milliseconds graceful_timeout = std::chrono::milliseconds(2s),
      isolated_sweep_report_t *sweep = nullptr,
      const std::optional<std::string> &session_cgroup = std::nullopt
    ) {
      if (session_instance_id.empty()) {
        return false;
      }

      bool direct_child_reap_complete = true;
      if (tracked_detached_children != nullptr) {
        direct_child_reap_complete = reap_tracked_detached_children(
          *tracked_detached_children,
          "detached session process"sv,
          false
        );
      }
      // Unfenced, no snapshot records an outsider, so this reports nothing.
      outside_session_reported_t outside_reported;
      const auto report_outside = [&outside_reported, reason, sweep](const isolated_session_process_snapshot_t &snapshot) {
        log_outside_session_processes(snapshot, outside_reported, reason);
        if (sweep) {
          sweep->outside_session_cgroup = static_cast<int>(outside_reported.size());
        }
      };
      for (int pass = 0; pass < 2; ++pass) {
        auto snapshot = isolated_session_process_snapshot_after_quiescence(session_instance_id, reason, session_cgroup);
        report_outside(snapshot);
        if (!snapshot.capture_complete) {
          BOOST_LOG(warning) << "process: exact-generation isolated process capture was incomplete "sv << reason;
          const auto unattributed = log_unattributed_processes(snapshot, reason);
          if (sweep) {
            sweep->capture_complete = false;
            sweep->unattributed = unattributed;
          }
          return false;
        }
        if (snapshot.owned.empty() && !snapshot.flatpak_sandboxes.empty()) {
          // Nothing the token names is left to end them, and they are never signalled themselves.
          BOOST_LOG(warning) << "process: "sv << snapshot.flatpak_sandboxes.size()
                             << " Flatpak sandbox process(es) of the generation remain, with no process the session "sv
                             << "token names left to end them "sv << reason;
          if (sweep) {
            sweep->sandboxes_remained = true;
          }
          return false;
        }
        if (snapshot.owned.empty()) {
          if (tracked_detached_children != nullptr) {
            direct_child_reap_complete = reap_tracked_detached_children(
                                           *tracked_detached_children,
                                           "detached session process"sv,
                                           false
                                         ) &&
                                         direct_child_reap_complete;
          }
          return direct_child_reap_complete &&
                 (tracked_detached_children == nullptr || tracked_detached_children->empty());
        }

        BOOST_LOG(info) << "process: terminating "sv << snapshot.owned.size()
                        << " exact-generation isolated process(es) "sv << reason;
        if (sweep) {
          sweep->terminated_any = true;
        }
        const auto pass_timeout = pass == 0 ? graceful_timeout : std::chrono::milliseconds(2s);
        const bool terminated = terminate_pidfds(snapshot.owned, pass_timeout, 1s, "isolated session process"sv);
        if (tracked_detached_children != nullptr) {
          direct_child_reap_complete = reap_exited_direct_children(
                                         snapshot.owned,
                                         "detached session process"sv
                                       ) &&
                                       direct_child_reap_complete;
          direct_child_reap_complete = reap_tracked_detached_children(
                                         *tracked_detached_children,
                                         "detached session process"sv,
                                         true
                                       ) &&
                                       direct_child_reap_complete;
        }
        if (!terminated) {
          BOOST_LOG(warning) << "process: exact-generation isolated processes remained after bounded pidfd cleanup "sv
                             << reason;
        }
        if (!snapshot.flatpak_sandboxes.empty()) {
          // A sandbox exits once the app inside it has; give it a moment after the app's processes.
          if (sweep) {
            sweep->sandboxes_remained = true;
          }
          (void) wait_for_pidfds_exit(snapshot.flatpak_sandboxes, 2s);
        }
      }

      const auto final_snapshot = isolated_session_process_snapshot_after_quiescence(session_instance_id, reason, session_cgroup);
      report_outside(final_snapshot);
      if (sweep && !final_snapshot.capture_complete) {
        sweep->capture_complete = false;
      }
      if (tracked_detached_children != nullptr) {
        direct_child_reap_complete = reap_tracked_detached_children(
                                       *tracked_detached_children,
                                       "detached session process"sv,
                                       true
                                     ) &&
                                     direct_child_reap_complete;
      }
      return final_snapshot.capture_complete &&
             final_snapshot.owned.empty() &&
             final_snapshot.flatpak_sandboxes.empty() &&
             direct_child_reap_complete &&
             (tracked_detached_children == nullptr || tracked_detached_children->empty());
    }

    struct steam_client_ownership_snapshot_t {
      std::vector<pidfd_handle_t> roots;
      std::vector<pidfd_handle_t> launcher_roots;
      std::vector<pidfd_handle_t> helpers;
      std::vector<pidfd_handle_t> unowned;
      bool capture_complete = true;

      std::size_t owned_count() const {
        return roots.size() + launcher_roots.size() + helpers.size();
      }
    };

    using private_steam_graceful_shutdown_request_t = std::function<bool()>;
    constexpr auto private_steam_native_shutdown_timeout = 10s;
    constexpr auto private_steam_app_exit_timeout = 5s;
    constexpr auto private_steam_app_settle_time = 5s;
    constexpr auto private_steam_app_capture_timeout = 500ms;
    /// How long the app has to close after its windows are asked to, the way a player's click asks.
    constexpr auto private_steam_app_close_timeout = 10s;
    /// SIGTERM's grace when nothing could be asked to close first. It was two seconds, which is short
    /// for a Proton title that saves as it quits.
    constexpr auto private_steam_app_sigterm_timeout = 10s;
    /// SIGTERM's grace after a close request went unanswered: the app has had its chance to save.
    constexpr auto private_steam_app_sigterm_after_close_timeout = 5s;
    constexpr auto private_steam_app_sigkill_timeout = 1s;
    /// SIGTERM's grace before the app was asked to close first, kept only to size the budget below.
    constexpr auto private_steam_app_former_sigterm_timeout = 2s;
    /// How long the private session's X display has to take the close request. It answers in
    /// milliseconds; this only stops one that has wedged from holding the teardown. The time comes
    /// out of the budget below, because every wait after it is measured against its deadline.
    constexpr auto private_steam_app_close_request_timeout = 1s;

    /**
     * Everything the ordered private Steam stop may wait for in all: capture, the former SIGTERM grace,
     * the SIGKILL wait, Steam's app-stopped event and its settle, and the native shutdown. That is
     * what it could wait for before the app was asked to close first. The longer waits above come out
     * of this rather than on top of it, so the teardown, which holds the session lifecycle lock that a
     * new launch and a stop request's answer wait on, takes no longer in all than it could before.
     */
    constexpr std::chrono::milliseconds private_steam_stop_budget =
      private_steam_app_capture_timeout + private_steam_app_former_sigterm_timeout +
      private_steam_app_sigkill_timeout + private_steam_app_exit_timeout +
      private_steam_app_settle_time + private_steam_native_shutdown_timeout;

    /// The share of a budget a stage may wait: its own timeout, or what is left, whichever is less.
    std::chrono::milliseconds clamp_to_budget(std::chrono::milliseconds remaining, std::chrono::milliseconds timeout) {
      return std::max(0ms, std::min(remaining, timeout));
    }

    /// One deadline the stages of a private Steam stop share. Without one, a stage waits its own timeout.
    struct private_steam_stop_budget_t {
      std::optional<std::chrono::steady_clock::time_point> deadline;

      static private_steam_stop_budget_t starting_now() {
        return {std::chrono::steady_clock::now() + private_steam_stop_budget};
      }

      std::chrono::milliseconds clamp(std::chrono::milliseconds timeout) const {
        if (!deadline) {
          return timeout;
        }
        return clamp_to_budget(
          std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - std::chrono::steady_clock::now()),
          timeout
        );
      }
    };

    /// Ask the app whose lineage starts at a root process to close its windows. Returns how many
    /// windows were asked, and zero when none could be.
    using private_steam_app_close_request_t = std::function<int(pid_t app_root_pid)>;

    struct private_steam_app_stop_timeouts_t {
      std::chrono::milliseconds close = private_steam_app_close_timeout;
      std::chrono::milliseconds sigterm = private_steam_app_sigterm_timeout;
      std::chrono::milliseconds sigterm_after_close = private_steam_app_sigterm_after_close_timeout;
    };

    /// How the app lineage stopped, which the last session's facts keep.
    struct private_steam_app_stop_outcome_t {
      std::string path;  ///< exited_before_stop, close_request, sigterm or sigkill
      int windows_asked = 0;
      std::chrono::milliseconds waited {};
    };

    bool quiesce_session_owned_steam_app_before_native_shutdown(
      const proc::ctx_t &app,
      std::string_view session_instance_id,
      const boost::process::v1::environment &env,
      const private_steam_app_close_request_t &request_close,
      const private_steam_stop_budget_t &budget
    );

    template<typename Request, typename Wait>
    bool attempt_session_owned_steam_graceful_shutdown(
      Request &&request,
      Wait &&wait_for_exact_root
    ) {
      return std::forward<Request>(request)() &&
             std::forward<Wait>(wait_for_exact_root)();
    }

    bool should_request_session_owned_steam_graceful_shutdown(
      bool ownership_capture_complete,
      std::size_t root_count,
      std::size_t launcher_root_count,
      std::size_t unowned_count,
      bool request_available
    ) {
      return ownership_capture_complete &&
             root_count == 1 &&
             launcher_root_count == 0 &&
             unowned_count == 0 &&
             request_available;
    }

    std::optional<std::size_t> unique_top_level_steam_launcher(
      const std::vector<pidfd_handle_t> &launchers
    ) {
      std::optional<std::size_t> selected;
      for (std::size_t candidate_index = 0; candidate_index < launchers.size(); ++candidate_index) {
        bool descends_from_another_launcher = false;
        for (std::size_t ancestor_index = 0; ancestor_index < launchers.size(); ++ancestor_index) {
          if (candidate_index == ancestor_index) {
            continue;
          }
          const auto descends = proc_pid_descends_from(
            launchers[candidate_index].pid,
            launchers[ancestor_index].pid
          );
          if (!descends) {
            return std::nullopt;
          }
          if (*descends) {
            descends_from_another_launcher = true;
            break;
          }
        }
        if (!descends_from_another_launcher) {
          if (selected) {
            return std::nullopt;
          }
          selected = candidate_index;
        }
      }
      return selected;
    }

    void select_ordered_steam_root(steam_client_ownership_snapshot_t &snapshot) {
      if (snapshot.roots.size() == 1) {
        for (auto &launcher : snapshot.launcher_roots) {
          snapshot.helpers.emplace_back(std::move(launcher));
        }
        snapshot.launcher_roots.clear();
        return;
      }
      if (!snapshot.roots.empty()) {
        return;
      }

      const auto launcher_index = unique_top_level_steam_launcher(snapshot.launcher_roots);
      if (!launcher_index) {
        return;
      }
      for (std::size_t index = 0; index < snapshot.launcher_roots.size(); ++index) {
        if (index == *launcher_index) {
          snapshot.roots.emplace_back(std::move(snapshot.launcher_roots[index]));
        } else {
          snapshot.helpers.emplace_back(std::move(snapshot.launcher_roots[index]));
        }
      }
      snapshot.launcher_roots.clear();
    }

    std::vector<pidfd_handle_t> take_owned_steam_handles(steam_client_ownership_snapshot_t &snapshot) {
      std::vector<pidfd_handle_t> handles;
      handles.reserve(snapshot.owned_count());
      for (auto &handle : snapshot.roots) {
        handles.emplace_back(std::move(handle));
      }
      for (auto &handle : snapshot.launcher_roots) {
        handles.emplace_back(std::move(handle));
      }
      for (auto &handle : snapshot.helpers) {
        handles.emplace_back(std::move(handle));
      }
      snapshot.roots.clear();
      snapshot.launcher_roots.clear();
      snapshot.helpers.clear();
      return handles;
    }

    bool kill_private_steam_pidfds_immediately(steam_client_ownership_snapshot_t &snapshot) {
      auto handles = take_owned_steam_handles(snapshot);
      for (const auto &handle : handles) {
        if (!send_pidfd_signal(handle, SIGKILL)) {
          BOOST_LOG(error) << "process: exact private Steam pidfd SIGKILL failed pid="sv
                           << handle.pid << " error="sv << std::strerror(errno);
          return false;
        }
      }
      return wait_for_pidfds_exit(handles, private_steam_app_sigkill_timeout);
    }

    steam_client_ownership_snapshot_t steam_client_ownership_snapshot(std::string_view session_instance_id) {
      steam_client_ownership_snapshot_t snapshot;
      DIR *dir = opendir("/proc");
      if (!dir) {
        snapshot.capture_complete = false;
        return snapshot;
      }

      for (;;) {
        auto *entry = read_next_proc_entry(dir);
        if (entry == nullptr) {
          if (errno != 0) {
            snapshot.capture_complete = false;
          }
          break;
        }
        const std::string name = entry->d_name;
        if (!proc_pid_dir_name(name)) {
          continue;
        }
        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid <= 1 || pid == getpid()) {
          continue;
        }
        const auto identity_before = proc_start_time_ticks(pid);
        const auto comm_before = read_proc_status_file_result(pid, "comm");
        const auto cmdline_before = read_proc_status_file_result(pid, "cmdline");
        const auto status_before = read_proc_status_file_result(pid, "status");
        auto comm = boost::to_lower_copy(comm_before.bytes);
        boost::trim(comm);
        auto cmdline = cmdline_before.bytes;
        auto argv0 = proc_argv0_from_cmdline(cmdline);
        auto status = status_before.bytes;
        const bool before_reads_complete = comm_before.ok() && cmdline_before.ok() && status_before.ok();
        if (!before_reads_complete) {
          const auto read_is_ok_or_vanished = [](const proc_file_read_result_t &result) {
            return result.ok() || process_vanished_during_proc_read(result.error);
          };
          const bool all_failures_are_vanished =
            read_is_ok_or_vanished(comm_before) &&
            read_is_ok_or_vanished(cmdline_before) &&
            read_is_ok_or_vanished(status_before);
          if (!all_failures_are_vanished) {
            const auto descends_from_polaris = proc_pid_descends_from(pid, getpid());
            if (is_desktop_steam_client_process(comm, argv0) ||
                !descends_from_polaris || *descends_from_polaris) {
              snapshot.capture_complete = false;
            }
          }
          continue;
        }
        if (!is_active_steam_shutdown_ownership_process(comm, argv0, cmdline, status)) {
          continue;
        }
#ifdef POLARIS_TESTS
        if (pid == forced_steam_ownership_capture_failure_pid) {
          snapshot.capture_complete = false;
          continue;
        }
#endif
        if (!identity_before) {
          snapshot.capture_complete = false;
          continue;
        }

        int open_error = 0;
        auto handle = open_process_pidfd(pid, open_error);
        if (!handle) {
          if (open_error != ESRCH) {
            snapshot.capture_complete = false;
          }
          continue;
        }

        const auto comm_after = read_proc_status_file_result(pid, "comm");
        const auto cmdline_after = read_proc_status_file_result(pid, "cmdline");
        const auto status_after = read_proc_status_file_result(pid, "status");
        comm = boost::to_lower_copy(comm_after.bytes);
        boost::trim(comm);
        cmdline = cmdline_after.bytes;
        argv0 = proc_argv0_from_cmdline(cmdline);
        status = status_after.bytes;
        const bool after_reads_complete = comm_after.ok() && cmdline_after.ok() && status_after.ok();
        if (!after_reads_complete) {
          const auto current_identity = proc_start_time_ticks(pid);
          if (!pidfd_has_exited(*handle) ||
              (current_identity && !steam_pidfd_capture_identity_matches(identity_before, current_identity))) {
            snapshot.capture_complete = false;
          }
          continue;
        }
        if (!is_active_steam_shutdown_ownership_process(comm, argv0, cmdline, status)) {
          continue;
        }
#ifdef POLARIS_TESTS
        if (forced_steam_ownership_descendants_only) {
          if (!forced_steam_ownership_test_pids.contains(pid)) {
            const auto descends_from_test = proc_pid_descends_from(pid, getpid());
            if (!descends_from_test || !*descends_from_test) {
              continue;
            }
            forced_steam_ownership_test_pids.emplace(pid);
          }
        }
#endif
        auto identity_after = proc_start_time_ticks(pid);
#ifdef POLARIS_TESTS
        if (pid == forced_reused_exact_generation_pid && identity_after) {
          ++*identity_after;
        }
#endif
        if (!steam_pidfd_capture_identity_matches(identity_before, identity_after)) {
          bool captured_process_exited = pidfd_has_exited(*handle);
#ifdef POLARIS_TESTS
          if (pid == forced_reused_exact_generation_pid) {
            captured_process_exited = true;
          }
#endif
          if (!captured_process_exited || identity_after) {
            snapshot.capture_complete = false;
          }
          continue;
        }

        const auto environ = read_proc_status_file_result(pid, "environ");
        if (!environ.ok() || environ.bytes.empty()) {
          if (!pidfd_has_exited(*handle)) {
            snapshot.capture_complete = false;
          }
          continue;
        }
        // Session instance id is the gold standard; gamescope attach env is the
        // fallback when pressure-vessel strips POLARIS_SESSION_* (common for Steam).
        if (proc_environ_matches_isolated_session(environ.bytes, session_instance_id) ||
            proc_environ_is_gamescope_stream_attached(environ.bytes)) {
          switch (steam_client_process_role(comm, argv0)) {
            case steam_client_process_role_e::native_root:
              snapshot.roots.emplace_back(std::move(*handle));
              break;
            case steam_client_process_role_e::launcher_root:
              snapshot.launcher_roots.emplace_back(std::move(*handle));
              break;
            case steam_client_process_role_e::helper:
              snapshot.helpers.emplace_back(std::move(*handle));
              break;
          }
        } else {
          snapshot.unowned.emplace_back(std::move(*handle));
        }
#ifdef POLARIS_TESTS
        if (pid == forced_proc_directory_error_after_capture_pid) {
          forced_proc_directory_enumeration_error = true;
        }
#endif
      }

      closedir(dir);
      select_ordered_steam_root(snapshot);
      return snapshot;
    }

    bool steam_launch_cmdline_matches_appid(std::string_view cmdline, std::string_view appid) {
      return platf::steam_title::launch_cmdline_matches_appid(cmdline, appid);
    }

    struct private_steam_app_root_snapshot_t {
      std::vector<pidfd_handle_t> roots;
      bool capture_complete = true;
    };

    private_steam_app_root_snapshot_t private_steam_app_root_snapshot(
      std::string_view session_instance_id,
      std::string_view appid
    ) {
      private_steam_app_root_snapshot_t snapshot;
      DIR *dir = opendir("/proc");
      if (!dir) {
        snapshot.capture_complete = false;
        return snapshot;
      }
      for (;;) {
        auto *entry = read_next_proc_entry(dir);
        if (entry == nullptr) {
          if (errno != 0) {
            snapshot.capture_complete = false;
          }
          break;
        }
        const std::string name = entry->d_name;
        if (!proc_pid_dir_name(name)) {
          continue;
        }
        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid <= 1 || pid == getpid()) {
          continue;
        }
        const auto cmdline_before = read_proc_status_file_result(pid, "cmdline");
        if (!cmdline_before.ok()) {
          if (!process_vanished_during_proc_read(cmdline_before.error)) {
            const auto status = read_proc_status_file(pid, "status");
            if (!proc_status_is_zombie(status)) {
              snapshot.capture_complete = false;
            }
          }
          continue;
        }
        if (!steam_launch_cmdline_matches_appid(cmdline_before.bytes, appid)) {
          continue;
        }
        const auto environ_before = read_proc_status_file_result(pid, "environ");
        const auto identity_before = proc_start_time_ticks(pid);
        if (!environ_before.ok() ||
            !proc_environ_matches_isolated_session(environ_before.bytes, session_instance_id) ||
            !identity_before) {
          snapshot.capture_complete = false;
          continue;
        }
        int open_error = 0;
        auto handle = open_process_pidfd(pid, open_error);
        if (!handle) {
          if (!process_vanished_during_proc_read(open_error)) {
            snapshot.capture_complete = false;
          }
          continue;
        }
        const auto cmdline_after = read_proc_status_file_result(pid, "cmdline");
        const auto environ_after = read_proc_status_file_result(pid, "environ");
        const auto identity_after = proc_start_time_ticks(pid);
        if (!cmdline_after.ok() || !environ_after.ok() ||
            !steam_launch_cmdline_matches_appid(cmdline_after.bytes, appid) ||
            !proc_environ_matches_isolated_session(environ_after.bytes, session_instance_id) ||
            !steam_pidfd_capture_identity_matches(identity_before, identity_after)) {
          snapshot.capture_complete = false;
          continue;
        }
        snapshot.roots.emplace_back(std::move(*handle));
      }
      closedir(dir);
      return snapshot;
    }

    bool resume_or_kill_frozen_pidfds(const std::vector<pidfd_handle_t> &frozen) {
      bool all_safe = true;
      for (const auto &handle : frozen) {
        if (pidfd_has_exited(handle) || send_pidfd_signal(handle, SIGCONT)) {
          continue;
        }
        const auto resume_error = errno;
        if (resume_error == ESRCH || pidfd_has_exited(handle)) {
          continue;
        }
        BOOST_LOG(warning) << "process: exact private Steam app pidfd could not resume; sending SIGKILL pid="sv
                           << handle.pid << " error="sv << std::strerror(resume_error);
        if (!send_pidfd_signal(handle, SIGKILL) && errno != ESRCH && !pidfd_has_exited(handle)) {
          BOOST_LOG(error) << "process: exact private Steam app pidfd remained stopped after SIGCONT and SIGKILL failures pid="sv
                           << handle.pid << " error="sv << std::strerror(errno);
          all_safe = false;
        }
      }
      return all_safe;
    }

    /// Keep how the app stopped in the last session's facts, and hand it to a caller that asked.
    void record_private_steam_app_stop(
      private_steam_app_stop_outcome_t outcome,
      private_steam_app_stop_outcome_t *out
    ) {
      stream_stats::app_stop_t stop;
      stop.path = outcome.path;
      stop.windows_asked = outcome.windows_asked;
      stop.waited = outcome.waited;
      stop.target = "steam";
      stream_stats::record_app_stop(stop);
      if (out) {
        *out = std::move(outcome);
      }
    }

    /**
     * Ask the windows of a private session's app to close, on this session's own Xwayland and no
     * other. A Gamescope runtime has no display here to ask on. The exchange is bounded by timeout,
     * because it runs under the lifecycle lock and X has no timeout of its own.
     */
    private_session_attach::close_request_result_t request_private_app_window_close(
      std::string_view session_instance_id,
      private_session_attach::window_owner_test_t belongs_to_app,
      std::chrono::milliseconds timeout
    ) {
      if (session_instance_id.empty() || !stream_runtime::labwc::is_running() ||
          stream_runtime::labwc::session_instance_id() != session_instance_id) {
        return {};
      }
      const auto x11_display = stream_runtime::labwc::x11_display();
      const auto request = private_session_attach::request_x11_window_close_within(
        x11_display,
        std::move(belongs_to_app),
        timeout
      );
      if (request.timed_out) {
        BOOST_LOG(info) << "process: the private session's X display did not answer the close request within "sv
                        << timeout.count() << " ms"sv;
      } else if (request.status != private_session_attach::probe_status_e::ok) {
        BOOST_LOG(info) << "process: the private session's X display could not be asked to close the app's windows"sv;
      }
      return request;
    }

    std::filesystem::path private_session_runtime_dir() {
      const char *xdg = std::getenv("XDG_RUNTIME_DIR");
      return (xdg && *xdg) ? std::filesystem::path(xdg) : std::filesystem::path("/run/user") / std::to_string(getuid());
    }

    /**
     * Issue #234, the half a session can see coming: a Flatpak launcher already open on the host
     * desktop takes the session's `flatpak run` and starts the game itself, with the desktop's
     * environment and outside the private session. Ending the session then leaves both alone, since
     * the session started neither.
     */
    void warn_if_flatpak_app_already_running(const std::string &cmd) {
      const auto app_id = private_session_attach::flatpak_run_app_id(cmd);
      if (!app_id) {
        return;
      }
      const auto instances = flatpak_session_instances::read_live_instances(
        private_session_runtime_dir(),
        flatpak_session_instances::live_proc_reader()
      );
      const auto running = flatpak_session_instances::instances_of(instances, *app_id);
      if (running.empty()) {
        return;
      }
      BOOST_LOG(warning) << "private_session: "sv << *app_id << " is already running on the host (Flatpak instance "sv
                         << running.front().id << "). Flatpak hands this launch to that instance, so what it starts "sv
                         << "opens where that instance runs, not in the private session, and ending the session leaves "sv
                         << "it running. Quit it on the host before launching (issue #234)."sv;
    }

    /// pidfds for processes named by pid and start time. Each is checked again once open, so a pid
    /// reused since it was read is never signalled, and one already gone is left out.
    std::vector<pidfd_handle_t> open_exact_pidfds(const std::vector<flatpak_session_instances::process_t> &processes) {
      std::vector<pidfd_handle_t> handles;
      std::set<pid_t> opened;
      for (const auto &process : processes) {
        if (process.pid <= 1 || !opened.insert(process.pid).second) {
          continue;
        }
        int open_error = 0;
        auto handle = open_process_pidfd(process.pid, open_error);
        if (!handle) {
          continue;
        }
        const auto start = proc_start_time_ticks(process.pid);
        if (!start || *start != process.start_time || pidfd_has_exited(*handle)) {
          continue;
        }
        handles.emplace_back(std::move(*handle));
      }
      return handles;
    }

    std::vector<flatpak_session_instances::process_t> processes_of(const std::vector<flatpak_session_instances::member_t> &members) {
      std::vector<flatpak_session_instances::process_t> processes;
      processes.reserve(members.size());
      for (const auto &member : members) {
        processes.push_back(member.process);
      }
      return processes;
    }

    int signal_all(const std::vector<pidfd_handle_t> &handles, int signal_number) {
      int signalled = 0;
      for (const auto &handle : handles) {
        if (pidfd_has_exited(handle)) {
          continue;
        }
        if (send_pidfd_signal(handle, signal_number)) {
          ++signalled;
        } else {
          BOOST_LOG(warning) << "process: private app stop: pidfd signal "sv << signal_number << " failed pid="sv
                             << handle.pid << " error="sv << std::strerror(errno);
        }
      }
      return signalled;
    }

    /// Everything the host reads of each process for private_app_stop::classify, in one pass.
    std::vector<private_app_stop::process_facts_t> read_process_facts(
      const flatpak_session_instances::proc_reader_t &reader,
      const std::optional<std::filesystem::path> &held_image = std::nullopt
    ) {
      namespace fsi = flatpak_session_instances;
      // The kernel keeps a task's name to its first 15 bytes, so the launcher's own name can match too.
      const auto held_name = held_image ? held_image->filename().string().substr(0, 15) : std::string {};
      std::vector<private_app_stop::process_facts_t> facts;
      for (const auto pid : reader.all_pids()) {
        if (pid <= 1 || pid == getpid()) {
          continue;
        }
        const auto stat = reader.read(pid, "stat");
        const auto start = stat ? fsi::start_time_from_stat(*stat) : std::nullopt;
        const auto parent = stat ? fsi::parent_from_stat(*stat) : std::nullopt;
        if (!start || !parent) {
          continue;
        }
        private_app_stop::process_facts_t fact;
        fact.process = {pid, *start};
        fact.parent = *parent;
        if (auto comm = reader.read(pid, "comm")) {
          boost::trim(*comm);
          fact.comm = std::move(*comm);
        }
        if (fact.comm == "sleep" || (!held_name.empty() && fact.comm == held_name)) {
          // labwc's `sleep infinity` startup client is told apart by its arguments, and so are a
          // held AppImage's runtime and FUSE daemon.
          if (auto cmdline = reader.read(pid, "cmdline")) {
            fact.cmdline = std::move(*cmdline);
          }
        }
        if (const auto status = reader.read(pid, "status")) {
          fact.nspid = fsi::nspid_from_status(*status);
          fact.uid = proc_status_real_uid(*status);
        }
        if (const auto cgroup = reader.read(pid, "cgroup")) {
          fact.cgroup = fsi::cgroup_from_proc(*cgroup);
        }
        fact.environ = reader.read(pid, "environ");
        facts.push_back(std::move(fact));
      }
      return facts;
    }

    /// What the private app stop was asked to do, with everything a test may stand in for.
    struct private_app_stop_request_t {
      std::string session_instance_id;
      flatpak_session_instances::process_t supervisor;
      std::chrono::seconds exit_timeout {};
      bool immediate = false;
      /// A Steam context's app was stopped by the Steam lane just before, which keeps its own fact.
      bool steam_context = false;
      /// An Epic private session's own cgroup: the token alone admits nothing outside it.
      std::optional<std::string> session_cgroup;
      /// The retained AppImage whose mount the launcher runs from, ended after the phase.
      std::optional<std::filesystem::path> held_image;
      std::vector<std::string> launched_app_ids;
      std::filesystem::path runtime_dir;
      private_app_stop::timings_t timings;
      /// Asks the session's windows to close within a timeout.
      std::function<private_session_attach::close_request_result_t(
        private_session_attach::window_owner_test_t,
        std::chrono::milliseconds
      )>
        request_close;
    };

    /// What the private app stop found and did.
    struct private_app_stop_report_t {
      bool acted = false;  ///< it found something of the session's to stop
      private_app_stop::outcome_t outcome;
      stream_stats::app_stop_t stop;
      std::vector<pid_t> signalled_sigterm;  ///< every pid sent SIGTERM, for the tests
      std::vector<pid_t> signalled_sigkill;  ///< every pid sent SIGKILL, for the tests
      std::optional<pid_t> mount_first;  ///< the one pid of the mount sent SIGTERM first, for the tests
      std::vector<pid_t> mount_rest;  ///< the pids of the mount sent SIGTERM after that wait, for the tests
    };

    /**
     * Stop the session's apps the way a player would, in order, while the compositor is still up:
     * ask the game's windows to close, signal the game, quit the launcher that started it, and SIGKILL
     * a launcher's sandbox init only as the backstop. Only processes proven to be the session's are
     * signalled: those of the Flatpak instances it owns, and its own processes outside any sandbox.
     * The compositor, the shells that ran the launcher, and every instance the session did not start
     * are left alone.
     */
    private_app_stop_report_t stop_private_session_apps(const private_app_stop_request_t &request) {
      namespace fsi = flatpak_session_instances;
      private_app_stop_report_t report;
      const auto reader = fsi::live_proc_reader();
      const auto &token = request.session_instance_id;

      const auto instances = fsi::read_live_instances(request.runtime_dir, reader);
      const auto attribution = fsi::attribute(instances, {request.supervisor, token, request.launched_app_ids}, reader);

      if (!attribution.owned.empty()) {
        std::ostringstream owned;
        std::string previous_app;
        for (const auto &instance : attribution.owned) {
          if (owned.tellp() > 0) {
            owned << ", ";
          }
          owned << (instance.instance.app_id == previous_app ? "" : instance.instance.app_id) << '/'
                << instance.instance.id << ' ' << fsi::role_name(instance.role);
          previous_app = instance.instance.app_id;
        }
        BOOST_LOG(info) << "process: private app stop: session owns "sv << attribution.owned.size()
                        << " Flatpak instance(s) ["sv << owned.str() << "]; left alone "sv << attribution.left_alone
                        << " the session did not start"sv;
      }
      if (!attribution.left_alone_same_app.empty()) {
        BOOST_LOG(info) << "process: private app stop: "sv
                        << (attribution.owned.empty() ? "no session-owned Flatpak instance remains; "sv : ""sv)
                        << "left alone "sv << attribution.left_alone_same_app.size() << " instance(s) of "sv
                        << attribution.left_alone_same_app.front().app_id << " the session did not start"sv;
      }
      if (!attribution.unresolved.empty()) {
        BOOST_LOG(info) << "process: private app stop: "sv << attribution.unresolved.size()
                        << " Flatpak instance(s) could not be confirmed and are left alone, starting with "sv
                        << attribution.unresolved.front().app_id << '/' << attribution.unresolved.front().id;
      }

      const auto held_path = request.held_image ? std::make_optional(request.held_image->string()) : std::nullopt;
      const auto held_view = held_path ? std::make_optional(std::string_view {*held_path}) : std::nullopt;
      const auto facts = read_process_facts(reader, request.held_image);
      const auto session = private_app_stop::classify(facts, request.supervisor, token, instances, getuid(), request.session_cgroup, held_view);
      if (!session.launch_chain.empty()) {
        BOOST_LOG(info) << "process: private app stop: leaving "sv << session.launch_chain.size()
                        << " process(es) that ran the launcher to exit with it"sv;
      }

      // A pid namespace no instance left alone shares, so SIGKILL to its pid 1 ends only the session's.
      std::set<std::uint64_t> foreign_namespaces;
      for (const auto &instance : instances.live) {
        const bool owned = std::any_of(attribution.owned.begin(), attribution.owned.end(), [&instance](const auto &candidate) {
          return candidate.instance.id == instance.id;
        });
        if (!owned) {
          foreign_namespaces.insert(instance.pid_namespace);
        }
      }
      const auto init_ends_namespace = [&](const fsi::instance_t &instance) {
        const auto status = reader.read(instance.init.pid, "status");
        const auto nspid = status ? fsi::nspid_from_status(*status) : std::vector<pid_t> {};
        return nspid.size() >= 2 && nspid.back() == 1 && !foreign_namespaces.contains(instance.pid_namespace);
      };

      struct unit_t {
        const fsi::owned_instance_t *owned = nullptr;
        std::vector<fsi::member_t> apps;
        bool init_ends_namespace = false;
      };

      std::vector<unit_t> games;
      std::vector<unit_t> launchers;
      std::vector<unit_t> helpers;
      for (const auto &owned : attribution.owned) {
        const auto members = fsi::scope_members(owned.instance, token, instances.live, reader);
        unit_t unit {&owned, members ? fsi::app_processes(owned.instance, *members) : std::vector<fsi::member_t> {}, init_ends_namespace(owned.instance)};
        switch (owned.role) {
          case fsi::role_e::game:
            games.push_back(std::move(unit));
            break;
          case fsi::role_e::launcher:
            launchers.push_back(std::move(unit));
            break;
          case fsi::role_e::helper:
            helpers.push_back(std::move(unit));
            break;
        }
      }

      // With no game and nothing of the session's own, a launcher is the app: a Flatpak game or
      // emulator run directly, or a launcher whose game already quit. It is asked to close first.
      std::string app_label = games.empty() ? "app" : "game";
      bool launchers_are_the_app = games.empty() && session.session.empty() && !launchers.empty();
      if (launchers_are_the_app) {
        for (auto &launcher : launchers) {
          games.push_back(std::move(launcher));
        }
        launchers.clear();
      }

      std::vector<fsi::process_t> app_processes = session.session;
      // Every app process a pidfd is held for, by pid and start time, so one the app starts during
      // the phase, a crash handler or a respawned helper, is found and signalled with the rest.
      std::set<std::pair<pid_t, std::uint64_t>> tracked;
      private_app_stop::window_owners_t owners;
      // The close wait waits for the game's processes and for those whose windows were asked, not for
      // the rest of the session's own, which are ended after it.
      std::set<pid_t> game_pids;
      const auto asked_owners = std::make_shared<private_app_stop::asked_owners_t>();
      for (const auto &process : session.session) {
        owners.host.insert(process.pid);
      }
      std::vector<fsi::process_t> backstop_inits;
      std::vector<fsi::process_t> backstop_processes = session.session;
      for (const auto &game : games) {
        for (const auto &member : game.apps) {
          app_processes.push_back(member.process);
          game_pids.insert(member.process.pid);
          owners.host.insert(member.process.pid);
          if (member.nspid.size() >= 2) {
            owners.sandbox_app.insert(member.nspid.back());
          }
        }
        if (game.init_ends_namespace) {
          backstop_inits.push_back(game.owned->instance.init);
        } else {
          const auto processes = processes_of(game.apps);
          backstop_processes.insert(backstop_processes.end(), processes.begin(), processes.end());
        }
      }
      for (const auto *others : {&launchers, &helpers}) {
        for (const auto &unit : *others) {
          for (const auto &member : unit.apps) {
            if (member.nspid.size() >= 2) {
              owners.sandbox_other.insert(member.nspid.back());
            }
          }
        }
      }

      for (const auto &process : app_processes) {
        tracked.insert({process.pid, process.start_time});
      }
      auto app_handles = open_exact_pidfds(app_processes);
      auto backstop_init_handles = open_exact_pidfds(backstop_inits);
      auto backstop_process_handles = open_exact_pidfds(backstop_processes);
      // One pidfd per launcher's init, or none when it was already gone.
      std::vector<std::vector<pidfd_handle_t>> launcher_inits;
      std::vector<std::string> launcher_ids;
      for (const auto &launcher : launchers) {
        launcher_inits.push_back(open_exact_pidfds({launcher.owned->instance.init}));
        launcher_ids.push_back(launcher.owned->instance.app_id);
      }

      const auto current_members = [&](const fsi::owned_instance_t &owned) {
        const auto members = fsi::scope_members(owned.instance, token, instances.live, reader);
        return members ? *members : std::vector<fsi::member_t> {};
      };
      // Find what the app started since the phase began, by the same rules that found the rest.
      const auto track_new_app_processes = [&]() {
        std::vector<fsi::process_t> added;
        std::vector<fsi::process_t> added_backstop;
        const auto fresh = private_app_stop::classify(read_process_facts(reader, request.held_image), request.supervisor, token, instances, getuid(), request.session_cgroup, held_view);
        for (const auto &process : fresh.session) {
          if (tracked.insert({process.pid, process.start_time}).second) {
            added.push_back(process);
            added_backstop.push_back(process);
          }
        }
        for (const auto &game : games) {
          for (const auto &member : fsi::app_processes(game.owned->instance, current_members(*game.owned))) {
            if (tracked.insert({member.process.pid, member.process.start_time}).second) {
              added.push_back(member.process);
              game_pids.insert(member.process.pid);
              if (!game.init_ends_namespace) {
                added_backstop.push_back(member.process);
              }
            }
          }
        }
        for (auto &handle : open_exact_pidfds(added)) {
          app_handles.emplace_back(std::move(handle));
        }
        for (auto &handle : open_exact_pidfds(added_backstop)) {
          backstop_process_handles.emplace_back(std::move(handle));
        }
      };
      const auto record_signal = [&report](const std::vector<pidfd_handle_t> &handles, int signal_number) {
        auto &record = signal_number == SIGKILL ? report.signalled_sigkill : report.signalled_sigterm;
        for (const auto &handle : handles) {
          if (!pidfd_has_exited(handle)) {
            record.push_back(handle.pid);
          }
        }
      };

      private_app_stop::plan_t plan;
      plan.immediate = request.immediate;
      plan.exit_timeout = request.exit_timeout;
      plan.has_app = !app_handles.empty();
      plan.app_label = app_label;
      plan.launchers = launcher_ids;
      report.acted = plan.has_app || !plan.launchers.empty() || !helpers.empty();

      private_app_stop::actions_t actions;
      actions.ask_app_to_close = [&](std::chrono::milliseconds timeout) {
        if (!request.request_close) {
          return 0;
        }
        return request.request_close(private_app_stop::window_owner_test(owners, asked_owners), timeout).windows_asked;
      };
      actions.wait_app = [&](std::chrono::milliseconds timeout) {
        return wait_for_pidfds_exit(app_handles, timeout);
      };
      actions.wait_asked = [&](std::chrono::milliseconds timeout) {
        std::set<pid_t> asked;
        {
          std::lock_guard lock(asked_owners->mutex);
          asked = asked_owners->host;
        }
        return wait_for_pidfds_exit(app_handles, timeout, [&](const pidfd_handle_t &handle) {
          return game_pids.contains(handle.pid) || asked.contains(handle.pid);
        });
      };
      actions.sigterm_app = [&]() {
        track_new_app_processes();
        record_signal(app_handles, SIGTERM);
        return signal_all(app_handles, SIGTERM);
      };
      actions.sigkill_app = [&]() {
        track_new_app_processes();
        record_signal(backstop_init_handles, SIGKILL);
        record_signal(backstop_process_handles, SIGKILL);
        (void) signal_all(backstop_init_handles, SIGKILL);
        (void) signal_all(backstop_process_handles, SIGKILL);
      };
      actions.launcher_alive = [&](std::size_t index) {
        return !launcher_inits[index].empty() && !pidfd_has_exited(launcher_inits[index].front());
      };
      actions.settle_launchers = [&](std::chrono::milliseconds timeout) {
        std::vector<pidfd_handle_t> settle;
        for (const auto &launcher : launchers) {
          const auto members = current_members(*launcher.owned);
          auto handles = open_exact_pidfds(processes_of(private_app_stop::settle_processes(launcher.owned->instance, members)));
          for (auto &handle : handles) {
            settle.emplace_back(std::move(handle));
          }
        }
        if (settle.empty()) {
          return true;
        }
        BOOST_LOG(info) << "process: private app stop: waiting up to "sv << timeout.count() << " ms for "sv << settle.size()
                        << " process(es) the launcher ran for the "sv << app_label << " to return"sv;
        return wait_for_pidfds_exit(settle, timeout);
      };
      actions.sigterm_launcher = [&](std::size_t index) {
        const auto &launcher = launchers[index];
        auto handles = open_exact_pidfds(processes_of(fsi::app_processes(launcher.owned->instance, current_members(*launcher.owned))));
        record_signal(handles, SIGTERM);
        return signal_all(handles, SIGTERM);
      };
      actions.wait_launcher = [&](std::size_t index, std::chrono::milliseconds timeout) {
        return wait_for_pidfds_exit(launcher_inits[index], timeout);
      };
      actions.sigkill_launcher_init = [&](std::size_t index) {
        const auto &launcher = launchers[index];
        if (launcher.init_ends_namespace && !launcher_inits[index].empty()) {
          const auto &init = launcher_inits[index].front();
          BOOST_LOG(warning) << "process: private app stop: SIGKILL to sandbox init pid="sv << init.pid
                             << " of launcher "sv << launcher.owned->instance.app_id;
          report.signalled_sigkill.push_back(init.pid);
          (void) send_pidfd_signal(init, SIGKILL);
          return;
        }
        // An init that is not pid 1 of a namespace of the session's alone ends nothing else, so its
        // processes are killed one by one.
        auto handles = open_exact_pidfds(processes_of(fsi::app_processes(launcher.owned->instance, current_members(*launcher.owned))));
        BOOST_LOG(warning) << "process: private app stop: SIGKILL to "sv << handles.size() << " process(es) of launcher "sv
                           << launcher.owned->instance.app_id;
        record_signal(handles, SIGKILL);
        (void) signal_all(handles, SIGKILL);
      };
      actions.wait_scopes = [&](std::chrono::milliseconds timeout) {
        std::vector<pidfd_handle_t> remaining;
        for (const auto &owned : attribution.owned) {
          auto handles = open_exact_pidfds(processes_of(current_members(owned)));
          for (auto &handle : handles) {
            remaining.emplace_back(std::move(handle));
          }
        }
        return remaining.empty() || wait_for_pidfds_exit(remaining, timeout);
      };

      const auto timings = request.held_image ? private_app_stop::with_mount_phase(request.timings) : request.timings;
      report.outcome = private_app_stop::run(plan, actions, timings);
      const auto &outcome = report.outcome;

      // The launcher has gone, so the mount it ran from can too. One first, then wait on both: SIGTERM
      // to the runtime that holds the mount also ends its FUSE daemon, and a daemon signalled again
      // meanwhile dies before it unmounts, which leaves a dead mount in /tmp until reboot.
      if (request.held_image) {
        const auto mount = open_exact_pidfds(
          private_app_stop::classify(read_process_facts(reader, request.held_image), request.supervisor, token, instances, getuid(), request.session_cgroup, held_view).held_appimage
        );
        if (!mount.empty()) {
          BOOST_LOG(info) << "process: private app stop: ending the AppImage mount's "sv << mount.size() << " process(es) now the launcher has gone"sv;
          report.mount_first = mount.front().pid;
          (void) send_pidfd_signal(mount.front(), SIGTERM);
          if (!wait_for_pidfds_exit(mount, timings.mount_first_wait)) {
            for (const auto &handle : mount) {
              if (!pidfd_has_exited(handle)) {
                report.mount_rest.push_back(handle.pid);
              }
            }
            (void) signal_all(mount, SIGTERM);
            if (!wait_for_pidfds_exit(mount, timings.mount_last_wait)) {
              BOOST_LOG(warning) << "process: private app stop: the AppImage mount's processes remain; the sweep after the compositor stop ends them"sv;
            }
          }
        }
      }

      auto &stop = report.stop;
      stop.path = outcome.path.empty() ? "exited_before_stop" : outcome.path;
      stop.windows_asked = outcome.windows_asked;
      stop.waited = outcome.waited;
      stop.target = attribution.owned.empty() ? "session" : "flatpak";
      if (!outcome.launchers.empty()) {
        stop.launcher = stream_stats::app_stop_t::launcher_t {outcome.launchers.front().app_id, outcome.launchers.front().path, outcome.launchers.front().waited};
      }
      if (!attribution.owned.empty() || attribution.left_alone > 0) {
        stream_stats::app_stop_t::flatpak_instances_t counts;
        for (const auto &owned : attribution.owned) {
          switch (owned.role) {
            case fsi::role_e::launcher:
              ++counts.launcher;
              break;
            case fsi::role_e::game:
              ++counts.game;
              break;
            case fsi::role_e::helper:
              ++counts.helper;
              break;
          }
        }
        counts.left_alone = attribution.left_alone;
        stop.flatpak_instances = counts;
      }

      if (report.acted) {
        BOOST_LOG(info) << "process: private app stop: done path="sv << stop.path << " launcher="sv
                        << (stop.launcher ? stop.launcher->path : "none"s) << " elapsed_ms="sv << outcome.elapsed.count()
                        << (outcome.drained ? ""sv : " with processes remaining"sv) << "; stopping the compositor"sv;
      } else {
        BOOST_LOG(info) << "process: private app stop: nothing of the session's is running; stopping the compositor"sv;
      }
      if (!request.steam_context) {
        stream_stats::record_app_stop(stop);
      }
      return report;
    }

    bool terminate_session_owned_steam_app_lineage(
      const proc::ctx_t &app,
      std::string_view session_instance_id,
      const private_steam_app_close_request_t &request_close = {},
      const private_steam_stop_budget_t &budget = {},
      const private_steam_app_stop_timeouts_t &timeouts = {},
      private_steam_app_stop_outcome_t *outcome = nullptr
    ) {
      const auto appid = steam_appid_for_context(app);
      if (appid.empty()) {
        return true;
      }
      auto roots = private_steam_app_root_snapshot(session_instance_id, appid);
      if (!roots.capture_complete || roots.roots.size() > 1) {
        BOOST_LOG(error) << "process: refusing private Steam app quiescence because exact AppID root capture was ambiguous appid="sv
                         << appid << " roots="sv << roots.roots.size();
        return false;
      }
      if (roots.roots.empty()) {
        BOOST_LOG(info) << "process: private Steam app is already quiescent appid="sv << appid;
        record_private_steam_app_stop({"exited_before_stop", 0, {}}, outcome);
        return true;
      }

      const auto app_root_pid = roots.roots.front().pid;
      const auto stop_started = std::chrono::steady_clock::now();
      const auto waited = [&stop_started]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stop_started);
      };

      // Ask first, the way a player closing the window would, while the app can still run to hear
      // it: a Proton title saves as it quits, and a signal gives it no chance to. Nothing is frozen
      // yet, so a lineage that closes is gone before any signal is sent.
      const int windows_asked = request_close ? request_close(app_root_pid) : 0;
      if (windows_asked > 0) {
        const auto close_wait = budget.clamp(timeouts.close);
        BOOST_LOG(info) << "process: asked the private Steam app to close "sv << windows_asked
                        << " window(s) the way a player would; waiting up to "sv << close_wait.count()
                        << " ms appid="sv << appid;
        if (wait_for_pidfds_exit(roots.roots, close_wait)) {
          BOOST_LOG(info) << "process: private Steam app closed after the close request appid="sv << appid
                          << " waited_ms="sv << waited().count();
          record_private_steam_app_stop({"close_request", windows_asked, waited()}, outcome);
          return true;
        }
        BOOST_LOG(info) << "process: private Steam app did not close within "sv << close_wait.count()
                        << " ms of the close request; asking it with SIGTERM appid="sv << appid;
      } else {
        BOOST_LOG(info) << "process: no window of the private Steam app takes a close request; asking it "sv
                        << "with SIGTERM appid="sv << appid;
      }
      const auto sigterm_wait = budget.clamp(windows_asked > 0 ? timeouts.sigterm_after_close : timeouts.sigterm);
      std::vector<pidfd_handle_t> frozen;
      std::set<pid_t> captured;
      for (auto &root : roots.roots) {
        if (!send_pidfd_signal(root, SIGSTOP)) {
          return false;
        }
        captured.emplace(root.pid);
        frozen.emplace_back(std::move(root));
      }
      auto resume_on_failure = util::fail_guard([&frozen]() {
        (void) resume_or_kill_frozen_pidfds(frozen);
      });

      const auto capture_deadline = std::chrono::steady_clock::now() + private_steam_app_capture_timeout;
      bool closure_complete = false;
      while (std::chrono::steady_clock::now() < capture_deadline) {
        bool added = false;
        bool capture_failed = false;
        DIR *dir = opendir("/proc");
        if (!dir) {
          return false;
        }
        for (;;) {
          auto *entry = read_next_proc_entry(dir);
          if (entry == nullptr) {
            if (errno != 0) {
              capture_failed = true;
            }
            break;
          }
          const std::string name = entry->d_name;
          if (!proc_pid_dir_name(name)) {
            continue;
          }
          const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
          if (pid <= 1 || pid == getpid() || captured.contains(pid)) {
            continue;
          }
          const auto status = read_proc_status_file(pid, "status");
          if (proc_status_is_zombie(status)) {
            continue;
          }
          const auto real_uid = proc_status_real_uid(status);
          if (!real_uid || *real_uid != getuid()) {
            continue;
          }
          const auto descends_before = proc_pid_descends_from(pid, app_root_pid);
          if (!descends_before) {
            capture_failed = true;
            continue;
          }
          if (!*descends_before) {
            continue;
          }
          const auto identity_before = proc_start_time_ticks(pid);
          int open_error = 0;
          auto handle = open_process_pidfd(pid, open_error);
          if (!handle) {
            if (!process_vanished_during_proc_read(open_error)) {
              capture_failed = true;
            }
            continue;
          }
          const auto identity_after = proc_start_time_ticks(pid);
          const auto descends_after = proc_pid_descends_from(pid, app_root_pid);
          if (!steam_pidfd_capture_identity_matches(identity_before, identity_after) ||
              !descends_after || !*descends_after ||
              !send_pidfd_signal(*handle, SIGSTOP)) {
            capture_failed = true;
            continue;
          }
          captured.emplace(pid);
          frozen.emplace_back(std::move(*handle));
          added = true;
        }
        closedir(dir);
        if (capture_failed) {
          return false;
        }
        if (!added) {
          closure_complete = true;
          break;
        }
        std::this_thread::sleep_for(10ms);
      }
      if (!closure_complete) {
        BOOST_LOG(error) << "process: private Steam app lineage did not quiesce during exact pidfd capture appid="sv << appid;
        return false;
      }

      for (const auto &handle : frozen) {
        if (!send_pidfd_signal(handle, SIGTERM)) {
          return false;
        }
      }
      if (!resume_or_kill_frozen_pidfds(frozen)) {
        return false;
      }
      resume_on_failure.disable();
      std::string path = "sigterm";
      if (!wait_for_pidfds_exit(frozen, sigterm_wait)) {
        BOOST_LOG(warning) << "process: exact private Steam app lineage did not exit "sv << sigterm_wait.count()
                           << " ms after SIGTERM; sending pidfd SIGKILL appid="sv << appid;
        path = "sigkill";
        for (const auto &handle : frozen) {
          if (!send_pidfd_signal(handle, SIGKILL)) {
            return false;
          }
        }
        if (!wait_for_pidfds_exit(frozen, private_steam_app_sigkill_timeout)) {
          return false;
        }
      } else {
        BOOST_LOG(info) << "process: private Steam app exited after SIGTERM appid="sv << appid
                        << " waited_ms="sv << waited().count();
      }
      record_private_steam_app_stop({path, windows_asked, waited()}, outcome);
      BOOST_LOG(info) << "process: exact private Steam app lineage drained before native shutdown appid="sv
                      << appid << " processes="sv << frozen.size() << " path="sv << path;
      return true;
    }

    bool terminate_session_owned_steam_before_cage_stop_impl(
      const proc::ctx_t &app,
      bool session_owned_cage,
      std::string_view session_instance_id,
      const boost::process::v1::environment &env,
      private_steam_graceful_shutdown_request_t request_graceful_shutdown,
      private_steam_app_close_request_t request_app_close = {}
    ) {
      // Taken before the first wait, so every stage below draws on it.
      const auto budget = private_steam_stop_budget_t::starting_now();
      const bool steam_context = context_uses_steam(app);
      if (!session_owned_cage || session_instance_id.empty() || !steam_context) {
        return false;
      }

      auto ownership = steam_client_ownership_snapshot(session_instance_id);
      if (!should_terminate_session_owned_steam_before_cage_stop(
            app,
            session_owned_cage,
            !session_instance_id.empty(),
            ownership.owned_count() > 0,
            !ownership.unowned.empty(),
            ownership.capture_complete
          )) {
        if (!ownership.capture_complete) {
          BOOST_LOG(warning) << "process: skipping pre-cage private Steam termination because pidfd ownership capture was incomplete"sv;
        } else if (!ownership.unowned.empty()) {
          BOOST_LOG(warning) << "process: skipping pre-cage private Steam termination because "sv
                             << ownership.unowned.size() << " active Steam client process(es) are not session-owned"sv;
        } else if (ownership.owned_count() == 0) {
          BOOST_LOG(info) << "process: skipping pre-cage private Steam termination because no session-owned Steam client is active"sv;
        }
        return false;
      }

      if (ownership.roots.size() != 1) {
        BOOST_LOG(warning) << "process: skipping ordered pre-cage private Steam termination because ownership capture found "sv
                           << ownership.roots.size() << " selected root process(es) and "sv
                           << ownership.launcher_roots.size() << " unresolved launcher root candidate(s)"sv;
        return false;
      }

      const bool no_unowned_steam = ownership.unowned.empty();
      if (!no_unowned_steam) {
        BOOST_LOG(info) << "process: leaving "sv << ownership.unowned.size()
                        << " non-session Steam client process(es) running"sv;
      }

      bool root_exited = pidfd_has_exited(ownership.roots.front());
      if (!root_exited &&
          no_unowned_steam &&
          should_request_session_owned_steam_graceful_shutdown(
            ownership.capture_complete,
            ownership.roots.size(),
            ownership.launcher_roots.size(),
            ownership.unowned.size(),
            static_cast<bool>(request_graceful_shutdown)
          )) {
        const bool app_quiescent = quiesce_session_owned_steam_app_before_native_shutdown(
          app,
          session_instance_id,
          env,
          request_app_close,
          budget
        );
        if (app_quiescent) {
          BOOST_LOG(info) << "process: requesting session-owned Steam native shutdown after exact app quiescence"sv;
          bool request_dispatched = false;
          root_exited = attempt_session_owned_steam_graceful_shutdown(
            [&]() {
              request_dispatched = request_graceful_shutdown();
              return request_dispatched;
            },
            [&]() {
              return wait_for_pidfds_exit(
                ownership.roots,
                budget.clamp(private_steam_native_shutdown_timeout)
              );
            }
          );
          if (root_exited) {
            BOOST_LOG(info) << "process: session-owned Steam client root exited after native shutdown request"sv;
          } else if (request_dispatched) {
            BOOST_LOG(warning) << "process: session-owned Steam native shutdown request did not stop the exact root; "sv
                               << "falling back to exact pidfd SIGKILL"sv;
          } else {
            BOOST_LOG(warning) << "process: session-owned Steam native shutdown request was not dispatched; "sv
                               << "falling back to exact pidfd SIGKILL"sv;
          }
        } else {
          BOOST_LOG(warning) << "process: private Steam app did not reach verified quiescence; "sv
                             << "skipping native shutdown and falling back to exact pidfd SIGKILL"sv;
        }
      }

      if (!root_exited) {
        BOOST_LOG(info) << "process: terminating the exact private Steam set with pidfd SIGKILL to avoid Steam's crashing shutdown destructor"sv;
        if (!kill_private_steam_pidfds_immediately(ownership)) {
          BOOST_LOG(warning) << "process: session-owned Steam remained after exact pidfd SIGKILL; "sv
                             << "continuing with isolated cage fallback cleanup"sv;
          return false;
        }
        root_exited = true;
      }

      auto survivors = steam_client_ownership_snapshot(session_instance_id);
      if (!survivors.capture_complete) {
        BOOST_LOG(warning) << "process: skipping private Steam survivor cleanup because post-root ownership capture was incomplete"sv;
        return false;
      }
      if (!survivors.unowned.empty()) {
        BOOST_LOG(warning) << "process: skipping private Steam survivor cleanup because "sv
                           << survivors.unowned.size() << " active Steam client process(es) are not session-owned"sv;
        return false;
      }
      if (survivors.owned_count() == 0) {
        BOOST_LOG(info) << "process: session-owned Steam client root drained all helpers before isolated cage stop"sv;
        return true;
      }

      const auto survivor_count = survivors.owned_count();
      BOOST_LOG(info) << "process: terminating "sv << survivor_count
                      << " session-owned Steam survivor process(es) after client-root drain"sv;
      if (kill_private_steam_pidfds_immediately(survivors)) {
        BOOST_LOG(info) << "process: session-owned Steam exited before isolated cage stop"sv;
        return true;
      }

      BOOST_LOG(warning) << "process: session-owned Steam survivors remained after exact pidfd SIGKILL; "sv
                         << "continuing with isolated cage fallback cleanup"sv;
      return false;
    }

    /**
     * Kill gamescope-attached Steam/game clients that pressure-vessel stripped of
     * POLARIS_SESSION_INSTANCE_ID. Does not touch the idle gamescope compositor,
     * Xwayland, reaper, or host helpers that only inherited attach env keys.
     *
     * Attach-env alone is not enough: hard-killing arbitrary X11 clients on the
     * idle compositor causes gamescope xwm "X11 I/O error" ABRT and takes down
     * the portal capture target.
     */
    bool terminate_gamescope_attached_session_clients(
      const std::string &steam_appid,
      std::string_view session_instance_id,
      std::vector<pidfd_handle_t> *frozen_generation = nullptr,
      unsigned capture_pass = 0
    ) {
      struct snapshot_t {
        std::vector<pidfd_handle_t> targets;
        bool capture_complete = true;
      } snapshot;
      std::vector<pidfd_handle_t> owned_frozen_generation;
      auto &frozen = frozen_generation ? *frozen_generation : owned_frozen_generation;
      std::set<pid_t> authorized_private_groups;
      std::set<pid_t> freeze_groups;
      auto resume_on_failure = util::fail_guard([&frozen, &freeze_groups]() {
        for (const auto group : freeze_groups) {
          (void) kill(-group, SIGCONT);
        }
        for (const auto &handle : frozen) {
          (void) send_pidfd_signal(handle, SIGCONT);
        }
      });
      (void) steam_appid;
      auto authority = isolated_session_process_snapshot_after_quiescence(
        session_instance_id,
        "before Gamescope attached session cleanup"
      );
      if (!authority.capture_complete) {
        return false;
      }
      // Nothing left with the session credential: cleanup is already done (game
      // quit before Moonlight cancel is the common case).
      if (authority.owned.empty()) {
        return true;
      }
      // Freeze targets: prefer true private session leaders (pid==pgid==sid).
      // Attach launches often keep polaris's SID (bwrap under the host process),
      // so fall back to process-group leaders that still carry the session id.
      std::set<pid_t> authorized_process_groups;
      for (auto &root : authority.owned) {
#ifdef POLARIS_TESTS
        if (root.pid == forced_reused_gamescope_attached_pid ||
            root.pid == forced_unreadable_gamescope_attached_pid) {
          return false;
        }
#endif
        const auto root_group = proc_group_session_from_stat(read_proc_status_file(root.pid, "stat"));
        if (!root_group) {
          BOOST_LOG(error) << "process: exact Gamescope root lacks stable PGID/SID metadata pid="sv << root.pid;
          return false;
        }
        if (root.pid == root_group->process_group && root_group->process_group == root_group->session) {
          authorized_private_groups.insert(root_group->session);
        }
        if (root.pid == root_group->process_group) {
          authorized_process_groups.insert(root_group->process_group);
        }
      }
      // Freeze private sessions *and* credentialed process groups. Attach Steam
      // (bwrap) often has pgid==pid but sid==polaris; private-only freeze would
      // reject those roots and brick cancel/launch.
      freeze_groups = authorized_private_groups;
      freeze_groups.insert(authorized_process_groups.begin(), authorized_process_groups.end());
      if (freeze_groups.empty()) {
        BOOST_LOG(error) << "process: exact Gamescope generation lacks a private session or process-group leader"sv;
        return false;
      }
      const auto root_in_freeze_set = [&freeze_groups, &authorized_private_groups](
                                       const auto &root_group
                                     ) {
        return authorized_private_groups.contains(root_group.session) ||
               freeze_groups.contains(root_group.process_group);
      };
      for (const auto &root : authority.owned) {
        const auto root_group = proc_group_session_from_stat(read_proc_status_file(root.pid, "stat"));
        if (!root_group || !root_in_freeze_set(*root_group)) {
          BOOST_LOG(error) << "process: exact Gamescope root is outside the authorized freeze set pid="sv << root.pid;
          return false;
        }
      }
      for (const auto group : freeze_groups) {
        if (kill(-group, SIGSTOP) != 0) {
          BOOST_LOG(error) << "process: failed to freeze exact Gamescope process group="sv << group;
          return false;
        }
      }
      std::this_thread::sleep_for(10ms);
      for (auto &root : authority.owned) {
#ifdef POLARIS_TESTS
        if (root.pid == forced_reused_gamescope_attached_pid ||
            root.pid == forced_unreadable_gamescope_attached_pid) {
          return false;
        }
#endif
        const auto root_group = proc_group_session_from_stat(read_proc_status_file(root.pid, "stat"));
        if (!root_group ||
            !root_in_freeze_set(*root_group) || pidfd_has_exited(root)) {
          return false;
        }
        if (std::none_of(frozen.begin(), frozen.end(), [&root](const auto &handle) {
              return handle.pid == root.pid;
            })) {
          frozen.emplace_back(std::move(root));
        }
      }
      const auto has_exact_private_group = [&freeze_groups, &authorized_private_groups](pid_t pid) -> std::optional<bool> {
        const auto membership = proc_group_session_from_stat(read_proc_status_file(pid, "stat"));
        if (!membership) {
          return std::nullopt;
        }
        return authorized_private_groups.contains(membership->session) ||
               freeze_groups.contains(membership->process_group);
      };
      DIR *dir = opendir("/proc");
      if (!dir) {
        return false;
      }
      auto close_dir = util::fail_guard([dir]() {
        closedir(dir);
      });

      const auto this_pid = getpid();

      for (;;) {
        auto *entry = read_next_proc_entry(dir);
        if (entry == nullptr) {
          break;
        }
        const std::string name = entry->d_name;
        if (!proc_pid_dir_name(name)) {
          continue;
        }
        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid <= 1 || pid == this_pid) {
          continue;
        }
        struct stat proc_dir_stat {};
        const auto proc_dir_path = "/proc/" + std::to_string(pid);
        if (lstat(proc_dir_path.c_str(), &proc_dir_stat) != 0) {
          if (errno != ENOENT && errno != ESRCH) {
            snapshot.capture_complete = false;
          }
          continue;
        }
        if (proc_dir_stat.st_uid != geteuid()) {
          continue;
        }
        const auto exact_private_group = has_exact_private_group(pid);
        if (!exact_private_group) {
          BOOST_LOG(error) << "process: incomplete private-group membership for pid="sv << pid;
          snapshot.capture_complete = false;
          continue;
        }
        if (!*exact_private_group) {
          continue;
        }
        if (std::any_of(frozen.begin(), frozen.end(), [pid](const auto &handle) {
              return handle.pid == pid;
            })) {
          continue;
        }

        const auto identity_before = proc_start_time_ticks(pid);
        auto comm_before = read_proc_status_file_result(pid, "comm");
        auto cmdline_before = read_proc_status_file_result(pid, "cmdline");
        auto environ_before = read_proc_status_file_result(pid, "environ");
#ifdef POLARIS_TESTS
        if (pid == forced_unreadable_gamescope_attached_pid) {
          environ_before = {{}, EACCES};
        }
#endif

        if (!identity_before || !comm_before.ok() || !cmdline_before.ok()) {
          const auto status = read_proc_status_file_result(pid, "status");
          if (status.ok() && proc_status_is_zombie(status.bytes)) {
            continue;
          }
          errno = 0;
          if (kill(pid, 0) != 0 && errno == ESRCH) {
            continue;
          }
          snapshot.capture_complete = false;
          continue;
        }
        if (!environ_before.ok()) {
          const auto status = read_proc_status_file_result(pid, "status");
          if (status.ok() && proc_status_is_zombie(status.bytes)) {
            continue;
          }
          errno = 0;
          if (kill(pid, 0) != 0 && errno == ESRCH) {
            continue;
          }
          snapshot.capture_complete = false;
          continue;
        }
        int open_error = 0;
        auto handle = open_process_pidfd(pid, open_error);
        if (!handle) {
          if (!process_vanished_during_proc_read(open_error)) {
            snapshot.capture_complete = false;
          }
          continue;
        }

        const auto comm_after = read_proc_status_file_result(pid, "comm");
        const auto cmdline_after = read_proc_status_file_result(pid, "cmdline");
        const auto environ_after = read_proc_status_file_result(pid, "environ");
        auto identity_after = proc_start_time_ticks(pid);
#ifdef POLARIS_TESTS
        if (pid == forced_reused_gamescope_attached_pid && identity_after) {
          ++*identity_after;
        }
#endif
        const auto group_after = has_exact_private_group(pid);
        const bool capture_matches =
          group_after && *group_after &&
          steam_pidfd_capture_identity_matches(identity_before, identity_after) &&
          comm_after.ok() && cmdline_after.ok() && environ_after.ok();
        if (!capture_matches) {
          if (!pidfd_has_exited(*handle)) {
            BOOST_LOG(error) << "process: private-group pidfd capture changed for pid="sv << pid;
            snapshot.capture_complete = false;
          }
          continue;
        }

        BOOST_LOG(debug) << "process: exact gamescope session client pidfd captured pid="sv << pid;
        snapshot.targets.emplace_back(std::move(*handle));
      }
      if (errno != 0) {
        snapshot.capture_complete = false;
      }
      for (const auto &root : frozen) {
        if (pidfd_has_exited(root)) {
          snapshot.capture_complete = false;
        }
      }
      if (!snapshot.capture_complete) {
        BOOST_LOG(error) << "process: exact-generation capture incomplete; refusing partial termination"sv;
        return false;
      }
      if (!snapshot.targets.empty()) {
        if (capture_pass >= 8) {
          BOOST_LOG(error) << "process: exact-generation process tree did not quiesce"sv;
          return false;
        }
        for (const auto &handle : snapshot.targets) {
          if (!send_pidfd_signal(handle, SIGSTOP)) {
            return false;
          }
        }
        for (auto &handle : snapshot.targets) {
          frozen.emplace_back(std::move(handle));
        }
        std::this_thread::sleep_for(10ms);
        return terminate_gamescope_attached_session_clients(
          steam_appid,
          session_instance_id,
          &frozen,
          capture_pass + 1
        );
      }

      if (frozen.empty()) {
        return false;
      }
      BOOST_LOG(info) << "process: terminating frozen exact-generation closure of "sv
                      << frozen.size() << " process(es)"sv;
      for (const auto &handle : frozen) {
        if (!send_pidfd_signal(handle, SIGKILL)) {
          return false;
        }
      }
      const bool ok = wait_for_pidfds_exit(frozen, 2s);
      ensure_idle_gamescope_alive_for_portal();
      return ok;
    }

    bool is_active_desktop_steam_client_process(
      std::string_view comm,
      std::string_view argv0_path,
      std::string_view cmdline,
      std::string_view status
    ) {
      return is_desktop_steam_client_process(comm, argv0_path) &&
             !proc_status_is_zombie(status) &&
             !is_transient_steam_client_cmdline(cmdline);
    }

#ifdef POLARIS_TESTS
    thread_local bool forced_desktop_steam_proc_open_error = false;
    thread_local pid_t forced_desktop_steam_proc_read_error_pid = -1;
    thread_local pid_t forced_desktop_steam_proc_environ_read_error_pid = -1;
    thread_local pid_t forced_desktop_steam_scan_only_pid = -1;
    // Not thread_local: a launch route under test answers on its server's thread.
    std::atomic<desktop_steam_double_t *> desktop_steam_double {nullptr};
#endif

    // Steam's client singleton is a FIFO at ~/.steam/steam.pipe: every
    // `steam ...` invocation (including `steam steam://rungameid/...`)
    // forwards its arguments to whatever instance is reading from that
    // pipe and then exits. The last Steam process can vanish from /proc
    // while teardown still holds the pipe, so process scanning alone
    // cannot tell when a new instance may safely own the singleton; a
    // launch URI forwarded in that window is swallowed by the dying
    // instance and the game never starts.
    bool steam_instance_pipe_listener_active(const std::string &pipe_path) {
      const int fd = open(pipe_path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
      if (fd < 0) {
        // ENXIO: FIFO exists but has no reader. ENOENT: no pipe at all.
        // Both mean no live instance owns the singleton. Fail closed
        // on any other error.
        return errno != ENXIO && errno != ENOENT;
      }
      close(fd);
      return true;
    }

    std::string account_home_directory() {
      constexpr std::size_t default_buffer_size = 16 * 1024;
      constexpr std::size_t maximum_buffer_size = 1024 * 1024;
      const auto configured_size = sysconf(_SC_GETPW_R_SIZE_MAX);
      const auto buffer_size = configured_size > 0 ?
        std::min(static_cast<std::size_t>(configured_size), maximum_buffer_size) :
        default_buffer_size;

      std::vector<char> buffer(buffer_size);
      passwd entry {};
      passwd *result = nullptr;
      if (getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &result) != 0 ||
          result == nullptr || entry.pw_dir == nullptr || *entry.pw_dir == '\0') {
        return {};
      }
      return entry.pw_dir;
    }

    std::optional<std::string> steam_instance_pipe_path(
      const std::optional<std::string> &home_env,
      const std::optional<std::string> &account_home
    ) {
      const std::string *home = nullptr;
      if (home_env && !home_env->empty()) {
        home = &*home_env;
      } else if (account_home && !account_home->empty()) {
        home = &*account_home;
      }
      if (home == nullptr) {
        return std::nullopt;
      }
      return (std::filesystem::path(*home) / ".steam/steam.pipe").string();
    }

    std::optional<std::string> steam_remote_command_path(
      const std::optional<std::string> &home_env,
      const std::optional<std::string> &account_home
    ) {
      const std::string *home = nullptr;
      if (home_env && !home_env->empty()) {
        home = &*home_env;
      } else if (account_home && !account_home->empty()) {
        home = &*account_home;
      }
      if (home == nullptr) {
        return std::nullopt;
      }
      return (
        std::filesystem::path(*home) /
        ".steam/root/ubuntu12_32/steam-runtime/amd64/usr/bin/steam-runtime-steam-remote"
      ).string();
    }

    std::optional<std::string> steam_instance_pipe_path() {
      const char *home = getenv("HOME");
      std::optional<std::string> home_env;
      if (home != nullptr) {
        home_env = home;
      }

      const auto account_home = account_home_directory();
      return steam_instance_pipe_path(
        home_env,
        account_home.empty() ? std::nullopt : std::optional<std::string> {account_home}
      );
    }

    bool steam_instance_singleton_released(const std::string &pipe_path) {
      return !steam_instance_pipe_listener_active(pipe_path);
    }

    using steam_shutdown_clock_t = std::chrono::steady_clock;

    bool wait_for_desktop_steam_quiescence(
      const std::function<bool()> &desktop_steam_active,
      const std::function<bool()> &singleton_released,
      const std::function<steam_shutdown_clock_t::time_point()> &now,
      const std::function<void(steam_shutdown_clock_t::duration)> &sleep_for,
      steam_shutdown_clock_t::duration timeout,
      steam_shutdown_clock_t::duration poll_interval,
      std::optional<steam_shutdown_clock_t::time_point> absolute_deadline = std::nullopt
    ) {
      if (timeout < steam_shutdown_clock_t::duration::zero() ||
          poll_interval <= steam_shutdown_clock_t::duration::zero()) {
        return false;
      }

      const auto deadline = absolute_deadline ? *absolute_deadline : now() + timeout;
      for (;;) {
        // Recheck the process state after observing the FIFO as released. This
        // prevents a Steam instance that starts during the FIFO probe from
        // being accepted as quiescent.
        if (!desktop_steam_active() &&
            singleton_released() &&
            !desktop_steam_active()) {
          return true;
        }

        const auto current = now();
        if (current >= deadline) {
          return false;
        }
        sleep_for(std::min(poll_interval, deadline - current));
      }
    }

    bool desktop_steam_client_active_impl() {
#ifdef POLARIS_TESTS
      if (const auto *steam = desktop_steam_double.load()) {
        return steam->running.load();
      }
#endif
      DIR *dir = nullptr;
#ifdef POLARIS_TESTS
      if (forced_desktop_steam_proc_open_error) {
        errno = EACCES;
      } else {
        dir = opendir("/proc");
      }
#else
      dir = opendir("/proc");
#endif
      if (!dir) {
        return true;
      }
      auto close_dir = util::fail_guard([dir]() {
        closedir(dir);
      });

      const auto this_pid = getpid();
      for (;;) {
        auto *entry = read_next_proc_entry(dir);
        if (entry == nullptr) {
          return errno != 0;
        }
        const std::string name = entry->d_name;
        if (!proc_pid_dir_name(name)) {
          continue;
        }

        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid <= 1 || pid == this_pid) {
          continue;
        }
#ifdef POLARIS_TESTS
        if (forced_desktop_steam_scan_only_pid > 0 && pid != forced_desktop_steam_scan_only_pid) {
          continue;
        }
#endif

        auto comm_result = read_proc_status_file_result(pid, "comm");
        auto cmdline_result = read_proc_status_file_result(pid, "cmdline");
        auto status_result = read_proc_status_file_result(pid, "status");
#ifdef POLARIS_TESTS
        if (pid == forced_desktop_steam_proc_read_error_pid) {
          comm_result = {{}, EACCES};
        }
#endif
        auto comm = boost::to_lower_copy(comm_result.bytes);
        boost::trim(comm);
        const auto cmdline = cmdline_result.bytes;
        const auto argv0 = proc_argv0_from_cmdline(cmdline);
        const auto status = status_result.bytes;
        const bool reads_complete = comm_result.ok() && cmdline_result.ok() && status_result.ok();
        if (!reads_complete) {
          if (is_active_desktop_steam_client_process(comm, argv0, cmdline, status)) {
            return true;
          }
          const auto read_is_ok_or_vanished = [](const proc_file_read_result_t &result) {
            return result.ok() || process_vanished_during_proc_read(result.error);
          };
          if (!read_is_ok_or_vanished(comm_result) ||
              !read_is_ok_or_vanished(cmdline_result) ||
              !read_is_ok_or_vanished(status_result)) {
            return true;
          }
          continue;
        }
        if (is_active_desktop_steam_client_process(comm, argv0, cmdline, status)) {
          auto environ_result = read_proc_status_file_result(pid, "environ");
#ifdef POLARIS_TESTS
          if (pid == forced_desktop_steam_proc_environ_read_error_pid) {
            environ_result = {{}, EACCES};
          }
#endif
          if (!environ_result.ok()) {
            if (process_vanished_during_proc_read(environ_result.error)) {
              continue;
            }
            // The guard protects the physical desktop. If ownership cannot be
            // read, keep treating this Steam process as desktop-owned.
            return true;
          }
          if (proc_environ_is_polaris_private_session(environ_result.bytes)) {
            BOOST_LOG(debug) << "process: ignoring private-session-marked Steam in desktop launch guard pid="sv
                             << pid;
            continue;
          }
          return true;
        }
      }
    }

    proc::desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_impl(
      bool private_stream_requested,
      bool mirror_desktop_explicit,
      bool app_uses_steam,
      bool desktop_steam_active,
      bool active_desktop_game,
      bool force_private_after_desktop_steam_shutdown
    ) {
      proc::desktop_launch_safety_policy_t policy;
      policy.desktopSteamActive = desktop_steam_active && app_uses_steam;
      policy.physicalDisplayRisk = active_desktop_game || policy.desktopSteamActive;
      policy.canMirrorDesktop = true;
      policy.canForceCloseDesktopSteamForPrivateStream = policy.desktopSteamActive;
      policy.forcePrivateStreamLabel = "Close desktop Steam and start private stream";
      policy.privateStreamUnavailableReason = policy.desktopSteamActive ?
        "Desktop Steam is already active. Private launch is blocked unless you close desktop Steam first." :
        (active_desktop_game ? "A desktop game is already active on this host." : "");

      policy.canLaunchPrivateStream = !policy.physicalDisplayRisk;

      if (mirror_desktop_explicit && policy.canMirrorDesktop) {
        policy.recommendedAction = "mirror_desktop";
        return policy;
      }

      if (private_stream_requested &&
          force_private_after_desktop_steam_shutdown &&
          policy.canForceCloseDesktopSteamForPrivateStream) {
        policy.canLaunchPrivateStream = true;
        policy.recommendedAction = "force_private_stream_after_desktop_steam_shutdown";
        return policy;
      }

      policy.canLaunchPrivateStream = !policy.physicalDisplayRisk;
      if (private_stream_requested && policy.canLaunchPrivateStream) {
        policy.recommendedAction = "launch_private_stream";
      } else if (private_stream_requested && policy.physicalDisplayRisk) {
        policy.recommendedAction = "refuse_private_stream";
      } else {
        policy.recommendedAction = "launch_desktop_stream";
      }
      return policy;
    }

    bool should_skip_steam_shutdown_undo_after_cage_cleanup(
      const proc::cmd_t &cmd,
      bool session_owned_cage
    ) {
      return session_owned_cage &&
             command_requests_steam_shutdown(cmd.undo_cmd);
    }

    std::string game_mode_title_to_remember(
      std::string_view appid,
      bool game_mode_session_live,
      bool already_running
    ) {
      // Only a title this launch opened is this launch's to close. One that was open already belongs
      // to whoever was playing it on the device, and a stream that joins it leaves it as it found it.
      if (appid.empty() || !game_mode_session_live || already_running) {
        return {};
      }
      return std::string {appid};
    }

    std::vector<std::string> game_mode_detached_commands(
      const std::vector<std::string> &detached,
      const std::string &appid,
      bool title_already_open
    ) {
      // Game Mode's Steam answers a second launch of a title with "An error occurred while
      // launching this game: Game already running", drawn over the game. So a Steam title gets one
      // direct launch there, whatever launch mode the app keeps for the desktop: the Big Picture
      // mode's pair opens Big Picture, which Game Mode already is, and launches the title twice. A
      // title that is open already gets none, and the stream joins it. What else the app runs
      // beside Steam still runs.
      std::vector<std::string> commands;
      if (!title_already_open && !appid.empty()) {
        const auto reference = detached.empty() ? std::string {"steam"} : detached.front();
        for (auto &command : canonical_steam_library_launch_commands(reference, appid)) {
          commands.emplace_back(std::move(command));
        }
      }
      for (const auto &command : detached) {
        if (!command_is_steam_library_launch_component(command)) {
          commands.emplace_back(command);
        }
      }
      return commands;
    }

    bool should_close_game_mode_title(
      std::string_view launched_appid,
      bool game_mode_session_live,
      bool session_ended_on_request
    ) {
      // End Session says it closes the host app. On a desktop host that is done by closing the Steam
      // the stream opened. In Game Mode that Steam is the session, so the title alone is asked to
      // close, and only when someone ended the session on purpose: End Session from a client, the
      // console's Close App or Disconnect, the terminate app. A paused session that times out, a
      // client that drops, an unpair, or a Polaris that is stopping or updating leaves the game
      // where the player left it.
      return !launched_appid.empty() && game_mode_session_live && session_ended_on_request;
    }

#ifdef __linux__
    bool game_mode_replaced_paused_topology(
      bool game_mode_session_live,
      std::string_view requested_topology,
      std::string_view paused_topology
    ) {
      // In Game Mode every launch streams the Game Mode screen, so a resume resolves to the
      // mirror of it. A stream that paused as anything else, a Private Stream most often, cannot
      // come back as it was, and the player is owed that reason instead of a bare 409.
      return game_mode_session_live && requested_topology == stream_display_policy::k_desktop_display &&
             paused_topology != requested_topology;
    }
#endif

    bool should_skip_steam_stop_undo_in_game_mode(
      const proc::cmd_t &cmd,
      bool game_mode_session_live
    ) {
      // Under Game Mode the running Steam is the session itself. An undo that stops Steam, whether
      // the app carried it or it was added as cleanup, would end Game Mode for whoever is holding
      // the device. The title that was launched belongs to that Steam and is left to it.
      return game_mode_session_live && prep_cmd_undo_stops_steam(cmd);
    }

    bool should_forward_steam_shutdown_undo_without_launch(
      const proc::ctx_t &app,
      const proc::cmd_t &cmd,
      bool session_owned_cage
    ) {
      // Never invoke the Steam bootstrap during isolated cleanup. The dedicated
      // steam-runtime-steam-remote executable forwards to whichever singleton
      // owns the FIFO and exits nonzero when no reader remains; unlike `steam
      // -shutdown`, it cannot start a replacement client. This covers desktop
      // handoff and stale private generations without trusting their marker.
      const auto configured = boost::trim_copy(cmd.undo_cmd);
      const auto canonical = canonical_steam_shutdown_command(configured);
      return !session_owned_cage &&
             command_requests_steam_shutdown(cmd.undo_cmd) &&
             cmd.do_cmd.empty() &&
             !cmd.elevated &&
             boost::iequals(configured, canonical) &&
             context_uses_steam(app) &&
             isolated_session_requires_exact_generation_cleanup(
               session_owned_cage,
               !app.detached.empty(),
               !app.cmd.empty()
             );
    }

    boost::process::v1::child run_steam_remote_shutdown_without_launch(
      const std::string &remote_path,
      boost::filesystem::path &working_dir,
      const boost::process::v1::environment &env,
      FILE *output,
      std::error_code &ec
    ) {
      // Execute the forwarding client directly. Going through `/usr/bin/steam`
      // is forbidden here because its fallback path bootstraps a new client.
      if (output != nullptr) {
        return boost::process::v1::child(
          remote_path,
          "-shutdown",
          env,
          boost::process::v1::start_dir(working_dir),
          boost::process::v1::std_in < boost::process::v1::null,
          boost::process::v1::std_out > output,
          boost::process::v1::std_err > output,
          boost::process::v1::limit_handles,
          ec
        );
      }
      return boost::process::v1::child(
        remote_path,
        "-shutdown",
        env,
        boost::process::v1::start_dir(working_dir),
        boost::process::v1::std_in < boost::process::v1::null,
        boost::process::v1::std_out > boost::process::v1::null,
        boost::process::v1::std_err > boost::process::v1::null,
        boost::process::v1::limit_handles,
        ec
      );
    }

    struct steam_remote_shutdown_dispatch_result_t {
      bool launch_error = false;
      bool timed_out = false;
      int exit_code = 0;
    };

    bool resolve_retained_steam_shutdown_claim(
      std::optional<proc::retained_steam_shutdown_t> &claim,
      const std::function<bool(const std::string &)> &listener_active,
      const std::function<bool(const std::string &)> &remote_available,
      const std::function<steam_remote_shutdown_dispatch_result_t(const proc::retained_steam_shutdown_t &)> &dispatch,
      const std::function<bool(const std::string &)> &wait_for_release
    ) {
      if (!claim) {
        return true;
      }
      if (claim->pipe_path.empty()) {
        return false;
      }
      if (!listener_active(claim->pipe_path)) {
        claim.reset();
        return true;
      }
      if (claim->remote_path.empty() || !remote_available(claim->remote_path)) {
        return false;
      }

      const auto result = dispatch(*claim);
      if (result.launch_error || result.timed_out) {
        return false;
      }
      if (result.exit_code != 0) {
        if (listener_active(claim->pipe_path)) {
          return false;
        }
        claim.reset();
        return true;
      }
      if (!wait_for_release(claim->pipe_path)) {
        return false;
      }

      claim.reset();
      return true;
    }

#endif

    void normalize_steam_big_picture_app(proc::ctx_t &ctx) {
      if (!is_steam_big_picture_app(ctx)) {
        return;
      }

      auto normalize_open_command = [&](const std::string &cmd) {
#ifdef __linux__
        return canonical_steam_library_bootstrap_command(cmd.empty() ? "steam" : cmd);
#else
        return canonical_steam_big_picture_command(cmd.empty() ? "steam" : cmd, "open/bigpicture");
#endif
      };

      for (auto &cmd : ctx.detached) {
        if (!(command_uses_steam_gamepadui_flag(cmd) || command_contains_steam_big_picture_open(cmd))) {
          continue;
        }

        const auto normalized = normalize_open_command(cmd);
        if (normalized == cmd) {
          continue;
        }

        BOOST_LOG(info) << "process: normalized Steam Big Picture detached launch command from ["
                        << cmd << "] to [" << normalized << ']';
        cmd = normalized;
      }

      if (!ctx.cmd.empty() &&
          (command_uses_steam_gamepadui_flag(ctx.cmd) || command_contains_steam_big_picture_open(ctx.cmd))) {
        const auto normalized = normalize_open_command(ctx.cmd);
        if (std::find(ctx.detached.begin(), ctx.detached.end(), normalized) == ctx.detached.end()) {
          ctx.detached.emplace_back(normalized);
        }
        BOOST_LOG(info) << "process: converted Steam Big Picture primary command into detached launch ["
                        << normalized << ']';
        ctx.cmd.clear();
      }

      bool stripped_mangohud = false;
      for (const char *key : {"MANGOHUD", "MANGOHUD_DLSYM", "MANGOHUD_CONFIG"}) {
        if (ctx.env_vars.erase(key) > 0) {
          stripped_mangohud = true;
        }
      }

      if (stripped_mangohud) {
        BOOST_LOG(info) << "process: removed MangoHud environment from Steam Big Picture to avoid Steam helper crashes";
      }

      for (auto &cmd : ctx.prep_cmds) {
        if (command_contains_steam_big_picture_close(cmd.undo_cmd) || command_requests_steam_shutdown(cmd.undo_cmd)) {
          cmd.managed_steam_cleanup = cmd.undo_cmd == canonical_steam_shutdown_command(cmd.undo_cmd) ||
                                      cmd.undo_cmd == "steam -shutdown" || cmd.undo_cmd == "setsid steam -shutdown" ||
                                      cmd.undo_cmd == "steam steam://close/bigpicture" || cmd.undo_cmd == "setsid steam steam://close/bigpicture";
          const auto shutdown_cmd = canonical_steam_shutdown_command(cmd.undo_cmd);
          if (cmd.managed_steam_cleanup && shutdown_cmd != cmd.undo_cmd) {
            // In memory only, on every read of an apps.json an older Polaris wrote, so not news.
            BOOST_LOG(debug) << "process: upgraded Steam Big Picture cleanup command from ["
                             << cmd.undo_cmd << "] to [" << shutdown_cmd << ']';
            cmd.undo_cmd = shutdown_cmd;
          }
        }
      }

      ensure_steam_cleanup_undo(ctx, "Steam Big Picture");
    }

    void normalize_steam_library_app(proc::ctx_t &ctx) {
      if (is_steam_big_picture_app(ctx)) {
        return;
      }

      // SB-5: recover appid from polaris-gamescope-session hardwire (prep "start <id>")
      // so library games stay mode-neutral even before inject/migration rewrites apps.json.
      std::string appid = ctx.steam_appid;
      const bool session_wired =
        boost::iequals(ctx.source, "polaris-gamescope-session") ||
        command_uses_polaris_gamescope_session(ctx.cmd) ||
        std::any_of(ctx.prep_cmds.begin(), ctx.prep_cmds.end(), [](const proc::cmd_t &cmd) {
          return command_uses_polaris_gamescope_session(cmd.do_cmd) ||
                 command_uses_polaris_gamescope_session(cmd.undo_cmd);
        });

      if (appid.empty()) {
        if (const auto detected = extract_steam_appid_from_command(ctx.cmd); detected) {
          appid = *detected;
        }
      }
      if (appid.empty()) {
        for (const auto &cmd : ctx.detached) {
          if (const auto detected = extract_steam_appid_from_command(cmd); detected) {
            appid = *detected;
            break;
          }
        }
      }
      if (appid.empty()) {
        for (const auto &cmd : ctx.prep_cmds) {
          if (const auto detected = extract_steam_appid_from_command(cmd.do_cmd); detected) {
            appid = *detected;
            break;
          }
        }
      }

      if (appid.empty() && !is_steam_library_app(ctx) && !session_wired) {
        return;
      }
      if (appid.empty()) {
        return;
      }

      ctx.steam_appid = appid;
      ctx.source = "steam";
      ctx.steam_launch_mode = proc::normalize_steam_launch_mode(ctx.steam_launch_mode);

      if (session_wired) {
        // Drop per-app polaris-gamescope-session shell; path runtime wraps env by mode.
        BOOST_LOG(info) << "process: unwrapping polaris-gamescope-session hardwire for Steam library appid="
                        << appid << " (mode-neutral launch)"sv;
        ctx.cmd.clear();
        ctx.prep_cmds.erase(
          std::remove_if(ctx.prep_cmds.begin(), ctx.prep_cmds.end(), [](const proc::cmd_t &cmd) {
            return command_uses_polaris_gamescope_session(cmd.do_cmd) ||
                   command_uses_polaris_gamescope_session(cmd.undo_cmd);
          }),
          ctx.prep_cmds.end()
        );
        ctx.auto_detach = true;
      }

      std::string reference_cmd = ctx.cmd;
      std::vector<nlohmann::json> preserved_detached;
      preserved_detached.reserve(ctx.detached.size());

      for (const auto &cmd : ctx.detached) {
        if (command_is_steam_library_launch_component(cmd) || command_uses_polaris_gamescope_session(cmd)) {
          if (reference_cmd.empty() && !command_uses_polaris_gamescope_session(cmd)) {
            reference_cmd = cmd;
          }
          continue;
        }
        preserved_detached.emplace_back(cmd);
      }

      if (!ctx.cmd.empty() &&
          (command_is_steam_library_launch_component(ctx.cmd) || command_uses_polaris_gamescope_session(ctx.cmd))) {
        BOOST_LOG(info) << "process: converted Steam library primary command into detached launch components"sv;
        ctx.cmd.clear();
      }

      const auto canonical_commands = canonical_steam_library_launch_commands(reference_cmd, appid, ctx.steam_launch_mode);
      ctx.detached.clear();
      ctx.detached.reserve(canonical_commands.size() + preserved_detached.size());
      for (const auto &cmd : canonical_commands) {
        ctx.detached.emplace_back(cmd);
      }
      for (auto &cmd : preserved_detached) {
        ctx.detached.emplace_back(std::move(cmd));
      }

      for (auto &cmd : ctx.prep_cmds) {
        if (command_contains_steam_big_picture_close(cmd.undo_cmd) || command_requests_steam_shutdown(cmd.undo_cmd)) {
          cmd.managed_steam_cleanup = cmd.undo_cmd == canonical_steam_shutdown_command(cmd.undo_cmd) ||
                                      cmd.undo_cmd == "steam -shutdown" || cmd.undo_cmd == "setsid steam -shutdown" ||
                                      cmd.undo_cmd == "steam steam://close/bigpicture" || cmd.undo_cmd == "setsid steam steam://close/bigpicture";
          const auto shutdown_cmd = canonical_steam_shutdown_command(cmd.undo_cmd);
          if (cmd.managed_steam_cleanup && shutdown_cmd != cmd.undo_cmd) {
            // In memory only, on every read of an apps.json an older Polaris wrote, so not news.
            BOOST_LOG(debug) << "process: upgraded Steam cleanup command from ["
                             << cmd.undo_cmd << "] to [" << shutdown_cmd << ']';
            cmd.undo_cmd = shutdown_cmd;
          }
        }
      }

      ensure_steam_cleanup_undo(ctx, "Steam library");
    }

    std::optional<int> coerce_json_int(const nlohmann::json &value) {
      try {
        if (value.is_number_integer() || value.is_number_unsigned()) {
          return value.get<int>();
        }

        if (value.is_number_float()) {
          return static_cast<int>(value.get<double>());
        }

        if (value.is_boolean()) {
          return value.get<bool>() ? 1 : 0;
        }

        if (value.is_string()) {
          const auto normalized = normalized_json_string(value.get<std::string>());
          if (normalized.empty()) {
            return std::nullopt;
          }

          size_t parsed_chars = 0;
          const int parsed_value = std::stoi(normalized, &parsed_chars);
          if (parsed_chars == normalized.size()) {
            return parsed_value;
          }
        }
      } catch (const std::exception &) {
      }

      return std::nullopt;
    }

    bool coerce_json_bool(const nlohmann::json &value, bool default_value) {
      try {
        if (value.is_boolean()) {
          return value.get<bool>();
        }

        if (value.is_number()) {
          return value.get<double>() != 0.0;
        }

        if (value.is_string()) {
          const auto normalized = normalized_json_string(value.get<std::string>());
          if (normalized == "true" || normalized == "on" || normalized == "yes" || normalized == "1") {
            return true;
          }
          if (normalized == "false" || normalized == "off" || normalized == "no" || normalized == "0") {
            return false;
          }
          return default_value;
        }

        if (value.is_array()) {
          if (value.empty()) {
            return default_value;
          }
          return coerce_json_bool(value[0], default_value);
        }

        if (value.is_null()) {
          return default_value;
        }

        if (value.is_object()) {
          return !value.empty();
        }
      } catch (const std::exception &) {
      }

      return default_value;
    }

    int json_int_member_or(const nlohmann::json &node, const char *key, int default_value) {
      if (!node.is_object()) {
        return default_value;
      }

      const auto it = node.find(key);
      if (it == node.end()) {
        return default_value;
      }

      const auto parsed_value = coerce_json_int(*it);
      return parsed_value.value_or(default_value);
    }

    struct parsed_display_mode_t {
      int width = 0;
      int height = 0;
      int fps = 0;  // milliHz
    };

    struct resolved_session_optimization_t {
      std::optional<parsed_display_mode_t> display_mode;
      std::optional<int> color_range;
      std::optional<bool> hdr;
      std::optional<bool> virtual_display;
      std::optional<int> target_bitrate_kbps;
      std::optional<int> nvenc_tune;
      std::optional<std::string> preferred_codec;
      std::string display_mode_source;
      std::string color_range_source;
      std::string hdr_source;
      std::string virtual_display_source;
      std::string bitrate_source;
      // The reason code behind bitrate_source, such as stability_preset_selected.
      std::string bitrate_reason;
      std::string nvenc_tune_source;
      std::string preferred_codec_source;
      std::vector<std::string> reasoning;
      std::vector<std::string> layers;
      std::string confidence;
      std::string cache_status;
      std::string normalization_reason;
      int recommendation_version = 0;
    };

    struct optimization_locks_t {
      bool display_mode = false;
      bool color_range = false;
    };

    std::string format_session_fps(int fps) {
      if (fps <= 0) {
        return "0";
      }

      const double fps_value = fps >= 1000 ? static_cast<double>(fps) / 1000.0 : static_cast<double>(fps);
      std::ostringstream stream;
      stream.imbue(std::locale::classic());
      stream << std::fixed << std::setprecision(fps % 1000 == 0 ? 0 : 3) << fps_value;
      return stream.str();
    }

    std::string format_display_mode(const parsed_display_mode_t &mode) {
      return std::to_string(mode.width) + "x" + std::to_string(mode.height) + "x" + format_session_fps(mode.fps);
    }

    bool display_modes_equal(const parsed_display_mode_t &lhs, const parsed_display_mode_t &rhs) {
      return lhs.width == rhs.width && lhs.height == rhs.height && lhs.fps == rhs.fps;
    }

    parsed_display_mode_t clamp_optimized_display_mode_to_client_request(const parsed_display_mode_t &candidate,
                                                                         const parsed_display_mode_t &requested) {
      auto clamped = candidate;

      if (requested.fps > 0 && clamped.fps > requested.fps) {
        clamped.fps = requested.fps;
      }

      if (requested.width > 0 && requested.height > 0 &&
          (clamped.width > requested.width || clamped.height > requested.height)) {
        clamped.width = requested.width;
        clamped.height = requested.height;
      }

      constexpr int balanced_floor_width = 1920;
      constexpr int balanced_floor_height = 1080;
      if (requested.width >= balanced_floor_width &&
          requested.height >= balanced_floor_height &&
          clamped.height < balanced_floor_height) {
        clamped.width = balanced_floor_width;
        clamped.height = balanced_floor_height;
      }

      return clamped;
    }

    void note_layer(resolved_session_optimization_t &resolved, const std::string &layer) {
      if (layer.empty() || std::find(resolved.layers.begin(), resolved.layers.end(), layer) != resolved.layers.end()) {
        return;
      }

      resolved.layers.push_back(layer);
    }

    void note_reasoning(resolved_session_optimization_t &resolved, const std::string &reasoning) {
      if (reasoning.empty()) {
        return;
      }

      resolved.reasoning.push_back(reasoning);
    }

    void append_normalization_reason(resolved_session_optimization_t &resolved, const std::string &reason) {
      if (reason.empty()) {
        return;
      }

      if (!resolved.normalization_reason.empty()) {
        resolved.normalization_reason += ' ';
      }
      resolved.normalization_reason += reason;
    }

#ifdef __linux__
    bool should_reprobe_deferred_cage_encoder(
      bool use_cage_compositor,
      bool no_active_sessions_at_launch,
      bool encoder_selected
    ) {
      return use_cage_compositor &&
             (no_active_sessions_at_launch || !encoder_selected);
    }
#endif
  }  // namespace

  std::string legacy_basis(const nlohmann::json &entry) {
    const auto enabled = [&](const char *key) {
      const auto value = entry.find(key);
      return value != entry.end() && coerce_json_bool(*value, false);
    };
    const bool mirror = enabled("desktop-mirror");
    const bool virtual_display = enabled("virtual-display");
    return mirror ? (virtual_display ? "both" : "desktop-mirror") :
                    (virtual_display ? "virtual-display" : "none");
  }

  std::string launch_as_from_legacy(const nlohmann::json &entry) {
    const auto basis = legacy_basis(entry);
    if (basis == "desktop-mirror" || basis == "both") {
      return "desktop_display";
    }
    if (basis == "virtual-display") {
      const auto source = boost::to_lower_copy(json_string_member_or(entry, "source"));
      return source.empty() || source == "manual" ? "host_virtual_display" : "host_default";
    }
    return "host_default";
  }

  std::string normalize_launch_as(const nlohmann::json &entry) {
    const auto stored = entry.find("launch-as");
    if (stored == entry.end()) {
      return launch_as_from_legacy(entry);
    }
    if (!stored->is_string()) {
      return "invalid";
    }
    const auto value = stored->get<std::string>();
    const auto basis = entry.find("launch-as-basis");
    if (basis != entry.end() && *basis != nlohmann::json(legacy_basis(entry))) {
      const auto mapped = launch_as_from_legacy(entry);
      BOOST_LOG(info) << "apps.json: [" << json_string_member_or(entry, "name") << "] Launch as " << value
                      << " predates a change to its old display flags; launching as " << mapped << ".";
      return mapped;
    }
    return value;
  }

  void write_launch_as(nlohmann::json &entry, std::string_view value) {
    entry["launch-as"] = std::string {value};
    entry["desktop-mirror"] = value == "desktop_display";
    entry["virtual-display"] = value == "host_virtual_display";
    entry["launch-as-basis"] = legacy_basis(entry);
  }

  void set_launch_as(ctx_t &ctx, std::string value) {
    ctx.launch_as = std::move(value);
    ctx.desktop_mirror = ctx.launch_as == "desktop_display";
    ctx.virtual_display = ctx.launch_as == "host_virtual_display";
  }

  boost::process::v1::environment desktop_steam_environment(boost::process::v1::environment env) {
    env.erase("POLARIS_SESSION_INSTANCE_ID");
    env.erase("POLARIS_PRIVATE_SESSION");
    return env;
  }

  std::string canonical_steam_shutdown_undo() {
    return canonical_steam_shutdown_command("setsid steam");
  }

  launch_probe_outcome_e launch_probe_outcome(
    bool matched,
    bool hdr_unservable,
    bool hdr_withheld_by_route,
    bool may_ignore_failure
  ) {
    if (matched) {
      return launch_probe_outcome_e::proceed;
    }
    // make_encode_session() refuses an HDR session on an encoder without dynamic range, and the
    // capture loop builds it again and again, so going on would start a stream that never shows a
    // frame. Where the route withholds HDR by policy, that is certain.
    if (hdr_unservable && hdr_withheld_by_route) {
      return launch_probe_outcome_e::refuse_hdr;
    }
    if (may_ignore_failure) {
      return launch_probe_outcome_e::continue_despite_failure;
    }
    // A probe that passed has an encoder; saying none could start sent people looking for one.
    return hdr_unservable ? launch_probe_outcome_e::refuse_hdr : launch_probe_outcome_e::refuse_no_encoder;
  }

  namespace {

    std::string join_layers(const std::vector<std::string> &layers) {
      std::ostringstream stream;
      for (std::size_t index = 0; index < layers.size(); ++index) {
        if (index > 0) {
          stream << '+';
        }
        stream << layers[index];
      }
      return stream.str();
    }

    std::string join_reasons(const std::vector<std::string> &reasons) {
      std::ostringstream stream;
      for (std::size_t index = 0; index < reasons.size(); ++index) {
        if (index > 0) {
          stream << " | ";
        }
        stream << reasons[index];
      }
      return stream.str();
    }

    double session_grading_target_fps(const stream_stats::stats_t &stats) {
      if (stats.session_target_fps > 0.0) {
        return stats.session_target_fps;
      }
      if (stats.encode_target_fps > 0.0) {
        return stats.encode_target_fps;
      }
      if (stats.requested_client_fps > 0.0) {
        return stats.requested_client_fps;
      }
      return stats.fps > 0.0 ? stats.fps : 0.0;
    }

    // Values from the retained ended session, as pause read it. Text goes through the trace's
    // known values, so the row never borrows this snapshot's strings.
    void copy_ended_session_for_trace(vrr_trace::host_history_run_t &run,
                                      const std::optional<stream_stats::ended_session_t> &ended) {
      run.snapshot_read = true;
      if (!ended) {
        return;
      }
      run.ended_session_generation = ended->session_generation;
      if (ended->vrr) {
        run.vrr = vrr_trace::host_history_vrr_t {
          ended->vrr->session_generation, ended->vrr->requested, ended->vrr->admission,
          ended->vrr->host_source_pacing, ended->vrr->watch_or_input_only
        };
      }
      if (ended->vrr_pacing) {
        const auto &pacing = *ended->vrr_pacing;
        run.pacing = vrr_trace::host_history_pacing_t {
          pacing.last.mode, pacing.ended, pacing.authority_lost, pacing.last.session_generation,
          pacing.last.capture_generation, pacing.trace_accepted_watermark
        };
      }
      run.codec = vrr_trace::known_codec(ended->codec);
      run.encoder_backend = vrr_trace::known_encoder_backend(ended->encoder_backend);
      run.start_outcome = vrr_trace::known_start_outcome(ended->start_outcome);
    }

    std::string grade_session_quality(const stream_stats::stats_t &stats, double target_fps) {
      if (stats.fps <= 0.0) {
        return "F";
      }

      const double effective_target = target_fps > 0.0 ? target_fps : session_grading_target_fps(stats);
      const double fps_ratio =
        (effective_target > 0.0 && stats.fps > 0.0) ? std::clamp(stats.fps / effective_target, 0.0, 1.5) : 1.0;
      const double media_packet_loss = stats.packet_loss_available ? stats.packet_loss : 0.0;

      if (fps_ratio >= 0.95 && media_packet_loss < 0.5 && stats.latency_ms < 20) {
        return "A";
      }
      if (fps_ratio >= 0.85 && media_packet_loss < 2.0 && stats.latency_ms < 40) {
        return "B";
      }
      if (fps_ratio >= 0.70 && media_packet_loss < 5.0) {
        return "C";
      }
      if (fps_ratio >= 0.50) {
        return "D";
      }
      return "F";
    }

    void set_session_env_var(boost::process::v1::environment &env,
                             std::unordered_set<std::string> &tracked_keys,
                             const std::string &key,
                             const std::string &value) {
      env[key] = value;
      platf::set_env(key, value);
      tracked_keys.insert(key);
    }

    bool is_reserved_session_env_key(std::string_view key) {
      return key == "POLARIS_SESSION_INSTANCE_ID"sv ||
             key == "POLARIS_PRIVATE_SESSION"sv;
    }

    void set_child_only_session_env_var(boost::process::v1::environment &env,
                                        std::unordered_set<std::string> &tracked_keys,
                                        const std::string &key,
                                        const std::string &value) {
      env[key] = value;
      tracked_keys.insert(key);
    }

#ifdef __linux__
    std::optional<std::string> copy_env_var(const char *key) {
      if (const char *value = std::getenv(key); value != nullptr) {
        return std::string(value);
      }

      return std::nullopt;
    }

    int normalized_audio_channel_count(int channel_count) {
      switch (channel_count) {
        case 6:
        case 8:
          return channel_count;
        case 2:
        default:
          return 2;
      }
    }

    void restore_env_var(const char *key, const std::optional<std::string> &value) {
      if (value) {
        platf::set_env(key, *value);
      } else {
        platf::unset_env(key);
      }
    }
#endif

    std::string env_value(const proc::ctx_t &app, const boost::process::v1::environment &env, const std::string &key) {
      if (const auto it = app.env_vars.find(key); it != app.env_vars.end()) {
        return it->second;
      }

      const char *current_value = getenv(key.c_str());
      if (current_value && *current_value) {
        return current_value;
      }

      const auto env_it = env.find(key);
      if (env_it != env.end()) {
        return env_it->to_string();
      }

      return {};
    }

    bool env_flag_enabled(const proc::ctx_t &app, const boost::process::v1::environment &env, const std::string &key) {
      const auto value = normalized_json_string(env_value(app, env, key));
      if (value.empty()) {
        return false;
      }

      return value != "0" && value != "false" && value != "off" && value != "no";
    }

    bool app_env_flag_enabled(const proc::ctx_t &app, const std::string &key) {
      const auto it = app.env_vars.find(key);
      if (it == app.env_vars.end()) {
        return false;
      }

      const auto value = normalized_json_string(it->second);
      if (value.empty()) {
        return false;
      }

      return value != "0" && value != "false" && value != "off" && value != "no";
    }

#ifdef __linux__
    bool cage_mangohud_allowed_for_session(const proc::ctx_t &app,
                                           bool use_cage_compositor,
                                           bool requested_headless) {
      if (!use_cage_compositor) {
        return true;
      }

      if (is_steam_big_picture_app(app)) {
        return false;
      }

      if (requested_headless) {
        return app_env_flag_enabled(app, "MANGOHUD");
      }

      return true;
    }

    enum class steam_game_process_event_kind_internal_e {
      none,
      started,
      stopped,
    };

    struct steam_game_process_event_internal_t {
      steam_game_process_event_kind_internal_e kind = steam_game_process_event_kind_internal_e::none;
      std::string appid;
    };

    struct steam_big_picture_guard_transition_internal_t {
      bool close_big_picture = false;
      bool open_big_picture = false;
      std::size_t active_games = 0;
    };

    std::optional<std::string> decimal_token_after(std::string_view line, std::string_view marker) {
      const auto marker_pos = line.find(marker);
      if (marker_pos == std::string_view::npos) {
        return std::nullopt;
      }

      const auto begin = marker_pos + marker.size();
      auto end = begin;
      while (end < line.size() && std::isdigit(static_cast<unsigned char>(line[end]))) {
        ++end;
      }
      if (end == begin) {
        return std::nullopt;
      }
      return std::string {line.substr(begin, end - begin)};
    }

    steam_game_process_event_internal_t parse_steam_game_process_event(std::string_view line) {
      auto payload = line;
      if (line.starts_with('[')) {
        const auto timestamp_end = line.find("] "sv);
        if (timestamp_end == std::string_view::npos) {
          return {};
        }
        payload = line.substr(timestamp_end + 2);
      }

      if (const auto removed_appid = decimal_token_after(payload, "Remove "sv); removed_appid) {
        const auto marker = "Remove "s + *removed_appid + " from running list";
        if (payload == marker || payload == marker + '\r') {
          return {steam_game_process_event_kind_internal_e::stopped, *removed_appid};
        }
      }

      const auto tracked_appid = decimal_token_after(payload, "AppID "sv);
      const auto tracked_prefix = tracked_appid ? "AppID "s + *tracked_appid + " adding PID " : ""s;
      if (!tracked_appid || !payload.starts_with(tracked_prefix) ||
          payload.find("steam-launch-wrapper"sv) == std::string_view::npos) {
        return {};
      }

      const auto launched_appid = decimal_token_after(line, "SteamLaunch AppId="sv);
      if (!launched_appid || *launched_appid != *tracked_appid) {
        return {};
      }

      return {steam_game_process_event_kind_internal_e::started, *tracked_appid};
    }

    steam_big_picture_guard_transition_internal_t apply_steam_big_picture_guard_event(
      std::unordered_set<std::string> &active_appids,
      std::string_view line
    ) {
      steam_big_picture_guard_transition_internal_t transition;
      const auto event = parse_steam_game_process_event(line);
      if (event.kind == steam_game_process_event_kind_internal_e::started) {
        const bool was_empty = active_appids.empty();
        const bool inserted = active_appids.emplace(event.appid).second;
        transition.close_big_picture = inserted && was_empty;
      } else if (event.kind == steam_game_process_event_kind_internal_e::stopped) {
        const bool removed = active_appids.erase(event.appid) > 0;
        transition.open_big_picture = removed && active_appids.empty();
      }
      transition.active_games = active_appids.size();
      return transition;
    }

    bool steam_big_picture_input_guard_enabled(
      const proc::ctx_t &app,
      bool use_cage_compositor,
      bool mirror_desktop,
      bool nested_wsi_session
    ) {
      // Nested Gamescope owns Steam as its primary child. Closing Big Picture
      // there can surface desktop Steam above the game instead of protecting a
      // separate background client, which is the labwc compatibility case.
      return use_cage_compositor &&
             !mirror_desktop &&
             !nested_wsi_session &&
             (is_steam_big_picture_app(app) ||
              proc::steam_launch_mode_is_big_picture(app.steam_launch_mode));
    }

    struct steam_game_process_log_identity_t {
      dev_t device = 0;
      ino_t inode = 0;

      bool operator==(const steam_game_process_log_identity_t &other) const {
        return device == other.device && inode == other.inode;
      }
    };

    std::optional<steam_game_process_log_identity_t> steam_game_process_log_identity(
      const std::filesystem::path &path
    ) {
      struct stat info {};
      if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        return std::nullopt;
      }
      return steam_game_process_log_identity_t {info.st_dev, info.st_ino};
    }

    bool open_steam_game_process_log_from_pinned_descriptor(std::ifstream &log, int fd) {
      log.open("/proc/self/fd/"s + std::to_string(fd));
      return static_cast<bool>(log);
    }

    enum class steam_game_process_log_snapshot_status_e {
      captured,
      absent,
      error,
    };

    struct steam_game_process_log_snapshot_result_t {
      steam_game_process_log_snapshot_status_e status = steam_game_process_log_snapshot_status_e::error;
      std::optional<steam_game_process_log_identity_t> identity;
      std::uintmax_t offset = 0;
      std::error_code error;
    };

    steam_game_process_log_snapshot_result_t snapshot_steam_game_process_log(
      const std::filesystem::path &path,
      const std::function<void()> &after_open = {}
    ) {
      const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) {
        const int open_errno = errno;
        if (open_errno == ENOENT) {
          return {steam_game_process_log_snapshot_status_e::absent, std::nullopt, 0, {}};
        }
        return {
          steam_game_process_log_snapshot_status_e::error,
          std::nullopt,
          0,
          std::error_code {open_errno, std::generic_category()},
        };
      }
      auto close_fd = util::fail_guard([fd]() {
        ::close(fd);
      });
      if (after_open) {
        after_open();
      }

      struct stat info {};
      if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        const int stat_errno = errno ? errno : EINVAL;
        return {
          steam_game_process_log_snapshot_status_e::error,
          std::nullopt,
          0,
          std::error_code {stat_errno, std::generic_category()},
        };
      }
      const auto end = ::lseek(fd, 0, SEEK_END);
      if (end < 0) {
        return {
          steam_game_process_log_snapshot_status_e::error,
          std::nullopt,
          0,
          std::error_code {errno, std::generic_category()},
        };
      }
      return {
        steam_game_process_log_snapshot_status_e::captured,
        steam_game_process_log_identity_t {info.st_dev, info.st_ino},
        static_cast<std::uintmax_t>(end),
        {},
      };
    }

    std::filesystem::path steam_game_process_log_path(
      const proc::ctx_t &app,
      const boost::process::v1::environment &env
    ) {
      const auto home = env_value(app, env, "HOME");
      if (home.empty()) {
        return {};
      }

      const std::array candidates {
        std::filesystem::path {home} / ".local/share/Steam/logs/gameprocess_log.txt",
        std::filesystem::path {home} / ".steam/steam/logs/gameprocess_log.txt",
      };
      for (const auto &candidate : candidates) {
        if (steam_game_process_log_identity(candidate)) {
          return candidate;
        }
      }
      return candidates.front();
    }

    bool wait_for_steam_app_stopped_event(
      const std::filesystem::path &path,
      const steam_game_process_log_snapshot_result_t &snapshot,
      std::string_view appid,
      const private_steam_stop_budget_t &budget
    ) {
      if (snapshot.status != steam_game_process_log_snapshot_status_e::captured ||
          !snapshot.identity) {
        return false;
      }
      auto cursor = snapshot.offset;
      const auto deadline = std::chrono::steady_clock::now() + budget.clamp(private_steam_app_exit_timeout);
      while (std::chrono::steady_clock::now() < deadline) {
        const auto current_identity = steam_game_process_log_identity(path);
        if (!current_identity || *current_identity != *snapshot.identity) {
          BOOST_LOG(warning) << "process: Steam gameprocess log changed identity while waiting for app stop appid="sv
                             << appid;
          return false;
        }
        std::ifstream log(path, std::ios::binary);
        if (!log) {
          return false;
        }
        log.seekg(static_cast<std::streamoff>(cursor), std::ios::beg);
        if (!log) {
          return false;
        }
        std::string line;
        while (std::getline(log, line)) {
          cursor += line.size() + 1;
          const auto event = parse_steam_game_process_event(line);
          if (event.kind == steam_game_process_event_kind_internal_e::stopped &&
              event.appid == appid) {
            std::this_thread::sleep_for(budget.clamp(private_steam_app_settle_time));
            return true;
          }
        }
        if (log.bad()) {
          return false;
        }
        std::this_thread::sleep_for(50ms);
      }
      return false;
    }

    bool quiesce_session_owned_steam_app_before_native_shutdown(
      const proc::ctx_t &app,
      std::string_view session_instance_id,
      const boost::process::v1::environment &env,
      const private_steam_app_close_request_t &request_close,
      const private_steam_stop_budget_t &budget
    ) {
      const auto appid = steam_appid_for_context(app);
      if (appid.empty()) {
        return true;
      }
      const auto log_path = steam_game_process_log_path(app, env);
      const auto log_snapshot = snapshot_steam_game_process_log(log_path);
      if (log_snapshot.status != steam_game_process_log_snapshot_status_e::captured) {
        BOOST_LOG(warning) << "process: cannot prove private Steam app stop because gameprocess log snapshot failed appid="sv
                           << appid;
        return false;
      }
      const auto roots_before = private_steam_app_root_snapshot(session_instance_id, appid);
      if (!roots_before.capture_complete || roots_before.roots.size() > 1) {
        return false;
      }
      if (!roots_before.roots.empty() &&
          !terminate_session_owned_steam_app_lineage(app, session_instance_id, request_close, budget)) {
        return false;
      }
      if (!wait_for_steam_app_stopped_event(log_path, log_snapshot, appid, budget)) {
        BOOST_LOG(warning) << "process: exact Steam app-stopped event did not arrive before native shutdown appid="sv
                           << appid;
        return false;
      }
      BOOST_LOG(info) << "process: verified private Steam app quiescence before native shutdown appid="sv << appid;
      return true;
    }

    bool dispatch_steam_big_picture_action(
      const std::string &reference_command,
      std::string_view action,
      const boost::process::v1::environment &env
    ) {
      const auto command = canonical_steam_big_picture_command(reference_command, action);
      try {
        std::error_code ec;
        boost::filesystem::path working_dir;
        auto child = platf::run_command(
          false,
          true,
          command,
          working_dir,
          env,
          nullptr,
          ec,
          nullptr
        );
        if (ec) {
          BOOST_LOG(warning) << "steam_input_guard: failed to dispatch ["sv << command
                             << "]: "sv << ec.message();
          return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (child.running(ec) && !ec && std::chrono::steady_clock::now() < deadline) {
          std::this_thread::sleep_for(50ms);
        }
        if (!ec && child.running(ec)) {
          std::error_code terminate_ec;
          child.terminate(terminate_ec);
          child.detach();
          BOOST_LOG(warning) << "steam_input_guard: timed out dispatching ["sv << command << ']';
          return false;
        }
        if (ec || child.exit_code() != 0) {
          BOOST_LOG(warning) << "steam_input_guard: dispatch failed ["sv << command
                             << "] exit="sv << child.exit_code()
                             << (ec ? " error="s + ec.message() : ""s);
          return false;
        }

        BOOST_LOG(info) << "steam_input_guard: completed ["sv << command << ']';
        return true;
      } catch (const std::exception &e) {
        BOOST_LOG(warning) << "steam_input_guard: dispatch threw for ["sv << command
                           << "]: "sv << e.what();
        return false;
      } catch (...) {
        BOOST_LOG(warning) << "steam_input_guard: dispatch threw for ["sv << command << ']';
        return false;
      }
    }

    void strip_mangohud_env(boost::process::v1::environment &env) {
      for (const char *key : {"MANGOHUD", "MANGOHUD_DLSYM", "MANGOHUD_CONFIG"}) {
        env.erase(key);
      }
    }
#endif

    bool app_gamepad_override_is_supported(const std::string &value) {
      if (value == "disabled"sv) {
        return true;
      }

      const auto supported_gamepads = platf::supported_gamepads(nullptr);
      return std::any_of(supported_gamepads.begin(), supported_gamepads.end(), [&](const auto &gamepad) {
        return gamepad.name == value;
      });
    }
  }  // namespace

  bool is_steam_big_picture_launcher(const ctx_t &app) {
    return is_steam_big_picture_app(app);
  }

  std::optional<emulator_library::entry_launch_t> resolve_emulator_entry_launch(const ctx_t &app) {
    if (!boost::iequals(boost::trim_copy(app.source), emulator_library::source_name)) {
      return std::nullopt;
    }
    std::string configured_launcher;
    if (!boost::trim_copy(app.rom_folder).empty()) {
      const auto sources_path = emulator_library::sources_path_for_apps_file(config::stream.file_apps, platf::appdata());
      if (const auto text = emulator_library::read_text_file(sources_path)) {
        configured_launcher = emulator_library::configured_launcher_for(emulator_library::parse_sources(*text), app.rom_folder);
      }
    }
    const char *path_env = std::getenv("PATH");
    auto resolved = emulator_library::resolve_entry_launch(
      app.emulator,
      app.rom_path,
      configured_launcher,
      game_library::library_home_roots(),
      path_env == nullptr ? std::string_view {} : std::string_view {path_env}
    );
    // A command the player edited runs as they wrote it, installed emulator or not.
    if (resolved && !emulator_library::generated_entry_command(*resolved->preset, app.rom_path, app.cmd, configured_launcher)) {
      return std::nullopt;
    }
    return resolved;
  }

  bool launches_nothing(const ctx_t &app) {
    const auto blank = [](const std::string &value) {
      return boost::trim_copy(value).empty();
    };
    return blank(app.cmd) && std::all_of(app.detached.begin(), app.detached.end(), blank) &&
      blank(app.steam_appid) && blank(app.emulator) && blank(app.rom_path) &&
      (blank(app.source) || boost::iequals(boost::trim_copy(app.source), "manual"));
  }

  static bool is_builtin_utility_uuid(const std::string &uuid) {
    return uuid == VIRTUAL_DISPLAY_UUID || uuid == FALLBACK_DESKTOP_UUID ||
           uuid == REMOTE_INPUT_UUID || uuid == TERMINATE_APP_UUID;
  }

  bool uses_bundled_utility_artwork(const ctx_t &app) {
    if (is_builtin_utility_uuid(app.uuid)) return true;
    // Official Epic games use the desktop display but still have game artwork.
    if (app.source == "epic_launcher" && epic_library::valid_identity(app.epic_identity)) return false;
    return app.desktop_mirror || launches_nothing(app);
  }

  std::filesystem::path artwork_read_path(const std::filesystem::path &path) {
    namespace fs = std::filesystem;
    // The checked reader requires an absolute path. Only discard "." here;
    // a parent traversal or symbolic link must still reach its normal refusal.
    if (path.empty() || path.is_absolute() || std::find(path.begin(), path.end(), "..") != path.end()) return path;
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    return ec ? path : absolute.lexically_normal();
  }

  std::string presentation_image_path(const ctx_t &app) {
    namespace fs = std::filesystem;
    const fs::path image(app.image_path);
    if (!app.desktop_mirror || image.filename() != "desktop.png" ||
        app.uuid.empty() || is_builtin_utility_uuid(boost::to_upper_copy(app.uuid)) ||
        !launches_nothing(app) || !app.catalog_record_id.empty() || !app.heroic_app_name.empty() ||
        !app.lutris_slug.empty() || epic_library::valid_identity(app.epic_identity) ||
        app.prep_cmds.size() != app.global_prep_cmd_count || app.state_cmds.size() != app.global_state_cmd_count) {
      return app.image_path;
    }
    // Only the supplied asset is a default. A player's own desktop.png is their chosen image.
    if (image != "desktop.png" && image != "./desktop.png" &&
        artwork_read_path(image) != artwork_read_path(resolve_bundled_asset("desktop.png"))) {
      return app.image_path;
    }
    const auto curated = artwork_read_path(resolve_bundled_asset("polaris-desktop.png"));
    std::error_code ec;
    return fs::is_regular_file(curated, ec) ? curated.string() : app.image_path;
  }

  bool is_stock_low_res_desktop(const ctx_t &app) {
    // Only the sample's own prep command counts: a host's global commands run ahead of it.
    const auto own = app.global_prep_cmd_count;
    return app.name == "Low Res Desktop" && launches_nothing(app) && app.prep_cmds.size() == own + 1 &&
      app.prep_cmds[own].do_cmd == "xrandr --output HDMI-1 --mode 1920x1080" &&
      app.prep_cmds[own].undo_cmd == "xrandr --output HDMI-1 --mode 1920x1200";
  }

  bool is_one_game(const ctx_t &app, bool include_desktop_display) {
    const auto present = [](const std::string &value) {
      return !boost::trim_copy(value).empty();
    };
    if (present(app.steam_appid)) {
      return true;
    }
    if (app.source == "epic_launcher") return epic_library::valid_identity(app.epic_identity);
    if ((!include_desktop_display && app.desktop_mirror) || launches_nothing(app) || is_steam_big_picture_launcher(app)) {
      return false;
    }
    const auto source = boost::trim_copy(app.source);
    if (boost::iequals(source, emulator_library::source_name)) {
      return present(app.rom_path);
    }
    if (boost::iequals(source, "heroic")) {
      return present(app.heroic_app_name);
    }
    if (boost::iequals(source, "lutris")) {
      return present(app.lutris_slug);
    }
    return true;
  }

  std::string artwork_launcher_record(const ctx_t &app) {
    // Identify the program by its saved launch binding. Imported games can have
    // the same display name as their launcher, and players can rename either.
    if (app.steam_appid == "250820") return "steamvr";
    if (app.steam_appid == "4690330" || app.steam_appid == "1070560" ||
        app.steam_appid == "1391110" || app.steam_appid == "1628350") return "steam-linux-runtime";
    if (app.source == "lutris" && (app.lutris_slug == "battlenet" || app.lutris_slug == "battle-net")) return "battlenet";
#ifdef __linux__
    if (app.source == "catalog" && !app.catalog_file_binding.empty()) {
      const auto binding = nlohmann::json::parse(app.catalog_file_binding, nullptr, false);
      if (binding.is_object() && library_catalog::field_text(binding, "source") == "linux-game-shortcuts") {
        const auto id = library_catalog::field_text(binding, "desktop_id");
        if (id == "com.epicgames.launcher.desktop" || id == "epic-games-launcher.desktop") return "epic";
        if (id == "com.moonlight_stream.Moonlight.desktop" || id == "moonlight.desktop") return "moonlight";
        if (id == "valve-steamvr.desktop" || id == "steam-250820.desktop") return "steamvr";
        if (id == "com.heroicgameslauncher.hgl.desktop") return "heroic";
        if (id == "net.lutris.Lutris.desktop" || id == "lutris.desktop") return "lutris";
        if (id == "com.valvesoftware.Steam.desktop" || id == "steam.desktop") return "steam";
      }
    }
#endif
    if (!app.steam_appid.empty() || !app.heroic_app_name.empty() || !app.lutris_slug.empty() || !app.rom_path.empty() ||
        (app.source == "epic_launcher" && epic_library::valid_identity(app.epic_identity))) return {};
    std::string target = boost::trim_copy(app.cmd);
    for (const auto &detached : app.detached) {
      const auto next = boost::trim_copy(detached);
      if (next.empty()) continue;
      if (!target.empty()) return {};
      target = next;
    }
    for (const auto prefix : {std::string_view{"setsid "},std::string_view{"/usr/bin/setsid "}}) {
      if (target.starts_with(prefix)) { target.erase(0,prefix.size()); break; }
    }
    if (target.starts_with("/usr/bin/")) target.erase(0,9);
    if (target == "heroic" || target == "flatpak run com.heroicgameslauncher.hgl") return "heroic";
    if (target == "lutris" || target == "flatpak run net.lutris.Lutris") return "lutris";
    if (target == "moonlight" || target == "flatpak run com.moonlight_stream.Moonlight") return "moonlight";
    if (target == "steam" || target == "flatpak run com.valvesoftware.Steam" || target == "steam -gamepadui" || target == "steam steam://open/bigpicture" ||
        target == "steam://open/bigpicture" || target == "flatpak run com.valvesoftware.Steam -gamepadui" ||
        target == "flatpak run com.valvesoftware.Steam steam://open/bigpicture") return "steam";
    return {};
  }

  bool records_play_history(const ctx_t &app) {
    return !app.uuid.empty() && !is_builtin_utility_uuid(app.uuid) &&
           !is_steam_big_picture_launcher(app) && is_one_game(app, true);
  }

  bool can_use_mangohud_tool(const ctx_t &app) {
#ifdef __linux__
    return !app.uuid.empty() && !is_steam_big_picture_launcher(app) && is_one_game(app) &&
           !app.env_vars.contains("MANGOHUD");
#else
    return false;
#endif
  }

#ifdef __linux__
  struct steam_big_picture_guard_runtime_t {
    std::atomic<bool> stop_requested {false};
    std::thread worker;
  };

  struct steam_big_picture_guard_snapshot_t {
    std::filesystem::path log_path;
    std::optional<steam_game_process_log_identity_t> identity;
    std::uintmax_t offset = 0;
  };

  namespace {
    using steam_big_picture_action_dispatch_t = std::function<bool(std::string_view)>;

    void run_steam_big_picture_input_guard(
      const std::shared_ptr<steam_big_picture_guard_runtime_t> &runtime,
      const std::filesystem::path &log_path,
      std::optional<steam_game_process_log_identity_t> initial_identity,
      std::uintmax_t initial_offset,
      const steam_big_picture_action_dispatch_t &dispatch_action
    ) {
      std::ifstream log;
      int pinned_log_fd = -1;
      std::optional<steam_game_process_log_identity_t> opened_identity;
      auto expected_identity = initial_identity;
      std::uintmax_t cursor = initial_offset;
      std::unordered_set<std::string> active_appids;
      bool big_picture_closed = false;
      bool first_open = true;
      auto next_close_attempt = std::chrono::steady_clock::time_point {};
      auto next_restore_attempt = std::chrono::steady_clock::time_point {};

      auto close_big_picture = [&]() {
        if (big_picture_closed || active_appids.empty()) {
          return true;
        }
        if (!dispatch_action("close/bigpicture"sv)) {
          next_close_attempt = std::chrono::steady_clock::now() + 1s;
          return false;
        }
        big_picture_closed = true;
        BOOST_LOG(info) << "steam_input_guard: closed Big Picture after Steam started a tracked game"sv;
        return true;
      };

      auto restore_big_picture = [&]() {
        if (!big_picture_closed) {
          return true;
        }
        if (!dispatch_action("open/bigpicture"sv)) {
          next_restore_attempt = std::chrono::steady_clock::now() + 1s;
          return false;
        }
        big_picture_closed = false;
        BOOST_LOG(info) << "steam_input_guard: restored Big Picture after tracked game exit"sv;
        return true;
      };

      auto restore_until_stopped = [&]() {
        while (big_picture_closed && !runtime->stop_requested.load(std::memory_order_acquire)) {
          if (std::chrono::steady_clock::now() >= next_restore_attempt) {
            restore_big_picture();
          }
          if (big_picture_closed) {
            std::this_thread::sleep_for(100ms);
          }
        }
      };

      auto close_log = [&]() {
        log.close();
        log.clear();
        if (pinned_log_fd >= 0) {
          ::close(pinned_log_fd);
          pinned_log_fd = -1;
        }
        opened_identity.reset();
      };

      try {
        BOOST_LOG(info) << "steam_input_guard: monitoring new Steam game lifecycle records in ["
                        << log_path.string() << ']';
        while (!runtime->stop_requested.load(std::memory_order_acquire)) {
          if (!log.is_open()) {
            const int candidate_fd = ::open(log_path.c_str(), O_RDONLY | O_CLOEXEC);
            if (candidate_fd < 0) {
              const int open_errno = errno;
              if (open_errno == ENOENT) {
                std::this_thread::sleep_for(100ms);
                continue;
              }
              BOOST_LOG(warning) << "steam_input_guard: Steam log open failed; compatibility guard disabled for this launch: "sv
                                 << std::error_code {open_errno, std::generic_category()}.message();
              break;
            }

            struct stat opened_info {};
            if (::fstat(candidate_fd, &opened_info) != 0 || !S_ISREG(opened_info.st_mode)) {
              const int stat_errno = errno ? errno : EINVAL;
              ::close(candidate_fd);
              BOOST_LOG(warning) << "steam_input_guard: Steam log identity is uncertain; compatibility guard disabled for this launch: "sv
                                 << std::error_code {stat_errno, std::generic_category()}.message();
              break;
            }
            const steam_game_process_log_identity_t candidate_identity {opened_info.st_dev, opened_info.st_ino};
            if (first_open && expected_identity && candidate_identity != *expected_identity) {
              ::close(candidate_fd);
              BOOST_LOG(warning) << "steam_input_guard: Steam log changed after the pre-launch snapshot; compatibility guard disabled for this launch"sv;
              break;
            }

            if (!open_steam_game_process_log_from_pinned_descriptor(log, candidate_fd)) {
              log.clear();
              ::close(candidate_fd);
              BOOST_LOG(warning) << "steam_input_guard: could not bind the Steam log stream to its pinned descriptor; compatibility guard disabled for this launch"sv;
              break;
            }
            pinned_log_fd = candidate_fd;
            opened_identity = candidate_identity;

            if (first_open && expected_identity) {
              log.seekg(static_cast<std::streamoff>(initial_offset), std::ios::beg);
              cursor = initial_offset;
            } else {
              log.seekg(0, std::ios::beg);
              cursor = 0;
            }
            if (!log) {
              close_log();
              BOOST_LOG(warning) << "steam_input_guard: could not seek the Steam log to its pre-launch cursor; compatibility guard disabled for this launch"sv;
              break;
            }
            first_open = false;
          }

          std::string line;
          while (!runtime->stop_requested.load(std::memory_order_acquire) && std::getline(log, line)) {
            if (log.eof()) {
              log.clear();
              log.seekg(static_cast<std::streamoff>(cursor), std::ios::beg);
              break;
            }
            cursor += line.size() + 1;
            const auto transition = apply_steam_big_picture_guard_event(active_appids, line);
            if (transition.close_big_picture) {
              close_big_picture();
            }
            if (transition.open_big_picture) {
              restore_big_picture();
            }
          }
          const bool log_read_failed = log.bad();
          log.clear();

          struct stat pinned_info {};
          const bool pinned_stat_failed = pinned_log_fd < 0 || ::fstat(pinned_log_fd, &pinned_info) != 0;
          const auto current_identity = steam_game_process_log_identity(log_path);
          const bool log_replaced = !current_identity || !opened_identity ||
                                    *current_identity != *opened_identity;
          const bool log_truncated = !pinned_stat_failed &&
                                     static_cast<std::uintmax_t>(pinned_info.st_size) < cursor;
          if (log_replaced || log_truncated || log_read_failed || pinned_stat_failed) {
            BOOST_LOG(warning) << "steam_input_guard: Steam game log became uncertain; restoring Big Picture and disabling the guard for this launch"sv;
            active_appids.clear();
            close_log();
            restore_until_stopped();
            break;
          }

          if (!big_picture_closed && !active_appids.empty() &&
              std::chrono::steady_clock::now() >= next_close_attempt) {
            close_big_picture();
          }
          if (big_picture_closed && active_appids.empty() &&
              std::chrono::steady_clock::now() >= next_restore_attempt) {
            restore_big_picture();
          }
          std::this_thread::sleep_for(100ms);
        }
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "steam_input_guard: watcher failed: "sv << e.what();
        if (big_picture_closed) {
          restore_big_picture();
        }
      } catch (...) {
        BOOST_LOG(error) << "steam_input_guard: watcher failed with an unknown exception"sv;
        if (big_picture_closed) {
          restore_big_picture();
        }
      }
      close_log();
    }
  }  // namespace
#endif

#if defined(POLARIS_TESTS)
#ifdef __linux__
  bool should_reprobe_deferred_cage_encoder_for_tests(
    bool use_cage_compositor,
    bool no_active_sessions_at_launch,
    bool encoder_selected
  ) {
    return should_reprobe_deferred_cage_encoder(
      use_cage_compositor,
      no_active_sessions_at_launch,
      encoder_selected
    );
  }

  bool steam_big_picture_input_guard_enabled_for_tests(
    const proc::ctx_t &app,
    bool use_cage_compositor,
    bool mirror_desktop,
    bool nested_wsi_session
  ) {
    return steam_big_picture_input_guard_enabled(
      app,
      use_cage_compositor,
      mirror_desktop,
      nested_wsi_session
    );
  }

  std::string steam_big_picture_log_path_for_tests(
    const proc::ctx_t &app,
    const boost::process::v1::environment &env
  ) {
    return steam_game_process_log_path(app, env).string();
  }

  bool steam_big_picture_atomic_snapshot_survives_path_replacement_for_tests() {
    static std::atomic<std::uint64_t> sequence {0};
    const auto path = std::filesystem::temp_directory_path() /
                      ("polaris-steam-atomic-snapshot-"s + std::to_string(::getpid()) + '-' +
                       std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".log");
    const auto rotated_path = std::filesystem::path {path.string() + ".rotated"};
    const std::string old_content = "old-log\n";
    {
      std::ofstream old_log(path, std::ios::trunc);
      old_log << old_content;
    }

    const auto result = snapshot_steam_game_process_log(path, [&]() {
      std::filesystem::rename(path, rotated_path);
      std::ofstream replacement(path, std::ios::trunc);
      replacement << "replacement-log-is-longer\n";
    });
    const auto rotated_identity = steam_game_process_log_identity(rotated_path);
    const auto replacement_identity = steam_game_process_log_identity(path);
    std::error_code cleanup_ec;
    std::filesystem::remove(path, cleanup_ec);
    cleanup_ec.clear();
    std::filesystem::remove(rotated_path, cleanup_ec);

    return result.status == steam_game_process_log_snapshot_status_e::captured &&
           result.identity && rotated_identity && replacement_identity &&
           *result.identity == *rotated_identity &&
           !(*result.identity == *replacement_identity) &&
           result.offset == old_content.size();
  }

  bool steam_big_picture_pinned_stream_survives_path_replacement_for_tests() {
    static std::atomic<std::uint64_t> sequence {0};
    const auto path = std::filesystem::temp_directory_path() /
                      ("polaris-steam-pinned-stream-"s + std::to_string(::getpid()) + '-' +
                       std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".log");
    const auto rotated_path = std::filesystem::path {path.string() + ".rotated"};
    const std::string old_content = "old-log";
    {
      std::ofstream old_log(path, std::ios::trunc);
      old_log << old_content << '\n';
    }

    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      return false;
    }
    auto close_fd = util::fail_guard([fd]() {
      ::close(fd);
    });
    std::filesystem::rename(path, rotated_path);
    {
      std::ofstream replacement(path, std::ios::trunc);
      replacement << "replacement-log" << '\n';
    }

    std::ifstream pinned_stream;
    const bool opened = open_steam_game_process_log_from_pinned_descriptor(pinned_stream, fd);
    std::string line;
    if (opened) {
      std::getline(pinned_stream, line);
    }
    std::error_code cleanup_ec;
    std::filesystem::remove(path, cleanup_ec);
    cleanup_ec.clear();
    std::filesystem::remove(rotated_path, cleanup_ec);
    return opened && line == old_content;
  }

  steam_game_process_event_t parse_steam_game_process_event_for_tests(std::string_view line) {
    const auto parsed = parse_steam_game_process_event(line);
    steam_game_process_event_kind_e kind = steam_game_process_event_kind_e::none;
    if (parsed.kind == steam_game_process_event_kind_internal_e::started) {
      kind = steam_game_process_event_kind_e::started;
    } else if (parsed.kind == steam_game_process_event_kind_internal_e::stopped) {
      kind = steam_game_process_event_kind_e::stopped;
    }
    return {kind, parsed.appid};
  }

  steam_big_picture_guard_transition_t apply_steam_big_picture_guard_event_for_tests(
    std::unordered_set<std::string> &active_appids,
    std::string_view line
  ) {
    const auto transition = apply_steam_big_picture_guard_event(active_appids, line);
    return {
      transition.close_big_picture,
      transition.open_big_picture,
      transition.active_games,
    };
  }

  std::vector<std::string> run_steam_big_picture_guard_file_scenario_for_tests(
    steam_big_picture_guard_file_scenario_e scenario
  ) {
    static std::atomic<std::uint64_t> sequence {0};
    const auto path = std::filesystem::temp_directory_path() /
                      ("polaris-steam-input-guard-"s + std::to_string(::getpid()) + '-' +
                       std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".log");
    const auto start_line =
      "[2026-07-14 12:09:51] AppID 2416450 adding PID 1741315 as a tracked process "
      "\"/steam/steam-launch-wrapper -- /steam/reaper SteamLaunch AppId=2416450 -- MOUSE.exe\""s;
    const auto stop_line = "[2026-07-14 12:20:00] Remove 2416450 from running list"s;
    const auto rotated_path = std::filesystem::path {path.string() + ".rotated"};

    {
      std::ofstream initial(path, std::ios::trunc);
      if (!initial) {
        throw std::runtime_error("could not create Steam guard test log");
      }
      initial << start_line << '\n';
    }

    const auto initial_identity = steam_game_process_log_identity(path);
    std::error_code size_ec;
    const auto initial_offset = std::filesystem::file_size(path, size_ec);
    if (!initial_identity || size_ec) {
      std::filesystem::remove(path, size_ec);
      throw std::runtime_error("could not snapshot Steam guard test log");
    }

    if (scenario == steam_big_picture_guard_file_scenario_e::replacement_before_watcher_start) {
      std::error_code rotate_ec;
      std::filesystem::rename(path, rotated_path, rotate_ec);
      if (rotate_ec) {
        throw std::runtime_error("could not rotate Steam guard test log before watcher start");
      }
      std::ofstream replacement(path, std::ios::trunc);
      replacement << std::string(initial_offset, 'x') << '\n' << start_line << '\n';
    }

    auto runtime = std::make_shared<steam_big_picture_guard_runtime_t>();
    std::mutex actions_mutex;
    std::condition_variable actions_changed;
    std::vector<std::string> actions;
    bool rejected_first_close = false;
    bool rejected_first_open = false;
    const steam_big_picture_action_dispatch_t dispatch_action = [&](std::string_view action) {
      bool accept = true;
      {
        std::lock_guard lock(actions_mutex);
        actions.emplace_back(action);
        if (scenario == steam_big_picture_guard_file_scenario_e::close_dispatch_retry &&
            action == "close/bigpicture"sv && !rejected_first_close) {
          rejected_first_close = true;
          accept = false;
        }
        if (scenario == steam_big_picture_guard_file_scenario_e::open_dispatch_retry &&
            action == "open/bigpicture"sv && !rejected_first_open) {
          rejected_first_open = true;
          accept = false;
        }
      }
      actions_changed.notify_all();
      return accept;
    };

    auto stop_and_join = [&]() {
      runtime->stop_requested.store(true, std::memory_order_release);
      if (runtime->worker.joinable()) {
        runtime->worker.join();
      }
    };
    auto cleanup = [&]() {
      std::error_code cleanup_ec;
      std::filesystem::remove(path, cleanup_ec);
      cleanup_ec.clear();
      std::filesystem::remove(rotated_path, cleanup_ec);
    };
    auto wait_for_actions = [&](std::size_t count) {
      std::unique_lock lock(actions_mutex);
      if (!actions_changed.wait_for(lock, 3s, [&]() { return actions.size() >= count; })) {
        throw std::runtime_error("Steam guard test action timeout");
      }
    };

    try {
      runtime->worker = std::thread([
        runtime,
        path,
        initial_identity,
        initial_offset,
        dispatch_action
      ]() {
        run_steam_big_picture_input_guard(
          runtime,
          path,
          initial_identity,
          initial_offset,
          dispatch_action
        );
      });

      if (scenario == steam_big_picture_guard_file_scenario_e::replacement_before_watcher_start) {
        std::unique_lock lock(actions_mutex);
        actions_changed.wait_for(lock, 500ms, [&]() { return !actions.empty(); });
        lock.unlock();
        stop_and_join();
        cleanup();
        std::lock_guard actions_lock(actions_mutex);
        return actions;
      }
      {
        std::unique_lock lock(actions_mutex);
        if (actions_changed.wait_for(lock, 300ms, [&]() { return !actions.empty(); })) {
          throw std::runtime_error("Steam guard consumed a stale lifecycle record");
        }
      }
      {
        std::ofstream append(path, std::ios::app);
        append << start_line << '\n';
      }
      wait_for_actions(1);

      if (scenario == steam_big_picture_guard_file_scenario_e::close_dispatch_retry) {
        wait_for_actions(2);
      } else if (scenario == steam_big_picture_guard_file_scenario_e::open_dispatch_retry) {
        std::ofstream append(path, std::ios::app);
        append << stop_line << '\n';
        append.close();
        wait_for_actions(3);
      } else if (scenario == steam_big_picture_guard_file_scenario_e::appended_lifecycle) {
        std::ofstream append(path, std::ios::app);
        append << stop_line << '\n';
        append.close();
        wait_for_actions(2);
      } else if (scenario == steam_big_picture_guard_file_scenario_e::truncation_while_closed) {
        std::ofstream truncate(path, std::ios::trunc);
        truncate.close();
        wait_for_actions(2);
      } else if (scenario == steam_big_picture_guard_file_scenario_e::replacement_with_stale_records_while_closed) {
        std::error_code rotate_ec;
        std::filesystem::rename(path, rotated_path, rotate_ec);
        if (rotate_ec) {
          throw std::runtime_error("could not rotate Steam guard test log");
        }
        std::ofstream replacement(path, std::ios::trunc);
        replacement << start_line << '\n';
        replacement.close();
        wait_for_actions(2);
        std::unique_lock lock(actions_mutex);
        actions_changed.wait_for(lock, 500ms, [&]() { return actions.size() >= 3; });
      }

      stop_and_join();
      cleanup();
      std::lock_guard lock(actions_mutex);
      return actions;
    } catch (...) {
      stop_and_join();
      cleanup();
      throw;
    }
  }
#endif

  bool should_publish_stream_ended_after_terminate_for_tests(bool had_running_app, int active_sessions, std::string_view session_state, bool cleanup_complete) {
    return should_publish_stream_ended_after_terminate(had_running_app, active_sessions, session_state, cleanup_complete);
  }

  nlohmann::json classify_host_pause_session_for_tests(
      const stream_stats::stats_t &stats,
      double target_fps,
      bool current_virtual_display) {
    const auto classification = classify_host_pause_session(
      stats,
      target_fps,
      current_virtual_display
    );
    return {
      {"health_grade", classification.health_grade},
      {"primary_issue", classification.primary_issue},
      {"host_render_limited", classification.host_render_limited}
    };
  }

#endif

#if defined(__linux__)
  bool launch_requests_desktop_takeover(
      const rtsp_stream::launch_session_t &launch_session) {
    if (launch_session.mirror_desktop) {
      return false;
    }
    const auto selection = launch_session.stream_mode.empty() ?
      std::string {stream_display_policy::configured_selection()} :
      launch_session.stream_mode;
    // Takeover has always won here, whether the client named it or the host defaults to it.
    if (selection == stream_display_policy::k_desktop_takeover) {
      return true;
    }
    // A host virtual display yields only to a client that named it. This has to answer exactly as
    // app_desktop_mirror_applies_for_mode does on the HTTP side: the two disagreeing is how a launch
    // comes to promise one topology and then deliver another.
    return launch_session.client_selected_topology &&
           stream_display_policy::desktop_mirror_yields_to_selection(selection);
  }

  bool app_desktop_mirror_applies(
      const proc::ctx_t &app,
      const rtsp_stream::launch_session_t &launch_session) {
    return app.desktop_mirror && !launch_requests_desktop_takeover(launch_session);
  }

  namespace {
    constexpr std::string_view game_mode_launch_as_reason =
      "The host is in Steam Game Mode, so every stream shows the Game Mode screen.";

    std::string launch_as_invalid_reason(std::string_view value) {
      if (value == stream_path::k_headless_dongle) {
        return "Headless Dongle rearranges the host's displays, so only the host can use it, under Where games run.";
      }
      return "apps.json names \"" + std::string {value} + "\", which is not a mode an app can launch as.";
    }

    int refuse_launch_as_unavailable(const ctx_t &app, std::string reason) {
      const auto *path = stream_path::find(app.launch_as);
      const auto label = path && path->id == app.launch_as ?
        stream_display_policy::label_for_selection(app.launch_as) : "an unknown mode";
      if (!reason.empty() && reason.back() != '.') reason += '.';
      return launch_failure::refuse(503, "app_launch_mode_unavailable",
        "This app is set to launch as " + label + ", which this host cannot run right now. " + reason,
        "Pick another mode under Launch as for this app in the Polaris console, or make " + label + " available on the host.");
    }
  }

  launch_selection_request_t launch_selection_request_from_session(const rtsp_stream::launch_session_t &session) {
    return {
      session.client_named_selection, session.stream_mode, session.mirror_desktop,
      session.virtual_display, session.user_locked_virtual_display, session.watch_only,
    };
  }

  int refuse_app_launch_as_unavailable(const ctx_t &app, std::string reason) {
    return refuse_launch_as_unavailable(app, std::move(reason));
  }

  launch_as_availability_t launch_as_availability(const ctx_t &app) {
    using verdict = stream_display_policy::app_launch_as_t::verdict_e;
    const auto pin = stream_display_policy::resolve_app_launch_as(app.launch_as, {});
    if (pin.verdict == verdict::not_a_launch_mode) {
      return {false, launch_as_invalid_reason(app.launch_as)};
    }
    if (pin.verdict == verdict::follow) return {};
    if (platf::game_mode_host::session_live()) return {false, std::string {game_mode_launch_as_reason}};
    return {stream_display_policy::selection_available(pin.selection),
      stream_display_policy::selection_unavailable_reason(pin.selection)};
  }

  namespace {
    std::mutex prelaunch_capture_ready_mutex;
    std::function<bool(std::string_view, std::string &)> prelaunch_capture_ready_for_tests;
  }  // namespace

  void set_prelaunch_capture_ready_for_tests(std::function<bool(std::string_view, std::string &)> ready) {
    std::lock_guard lock {prelaunch_capture_ready_mutex};
    prelaunch_capture_ready_for_tests = std::move(ready);
  }

  bool prelaunch_other_sessions_now(std::string &reason) {
    const auto sessions = rtsp_stream::session_snapshot({});
    if (proc.running() > 0) {
      reason = "an app is running on the host";
    } else if (sessions.active_sessions > 0 || sessions.pending_sessions > 0) {
      reason = "a stream is active or pending on the host";
    } else if (browser_stream::capture_active()) {
      reason = "a Browser Stream session is active";
    } else if (multiseat::installed_profile_service() != nullptr) {
      reason = "profile sessions are configured on the host";
    } else {
      return false;
    }
    return true;
  }

  prelaunch::outcome_t prelaunch_for_admitted_launch(
    prelaunch::entry_e entry,
    const ctx_t &app,
    const std::string &client_uuid,
    std::uint64_t lifecycle_generation,
    std::string_view expected_selection,
    std::function<bool()> cancelled
  ) {
    prelaunch::request_t request;
    request.entry = entry;
    request.client_uuid = client_uuid;
    request.lifecycle_generation = lifecycle_generation;
    // Epic Preview never performs a Game Mode transition. Both supported admissions
    // refuse a live Game Mode host before launching a desktop or private launcher.
    request.policy_enabled = app.leave_game_mode_before_launch && app.source != "epic_launcher";
    if (!request.policy_enabled) {
      // Off: no scan, no probe, nothing recorded. The launch is the one it always was.
      prelaunch::outcome_t outcome;
      outcome.state = prelaunch::state_e::not_needed;
      return outcome;
    }

    // The route this launch would use once the host is out of Game Mode: the app's pin, the exact
    // topology the client resolved, or the host's own mode that Game Mode is holding.
    using verdict = stream_display_policy::app_launch_as_t::verdict_e;
    const auto pin = stream_display_policy::resolve_app_launch_as(app.launch_as, {});
    std::string selection;
    if (pin.verdict == verdict::pinned) {
      selection = pin.selection;
    } else if (!expected_selection.empty()) {
      selection = std::string {expected_selection};
    } else {
      const auto held = stream_display_policy::game_mode_held_selection();
      selection = held.empty() ? stream_display_policy::configured_selection() : held;
    }
    request.private_route = !selection.empty() && selection != stream_display_policy::k_desktop_display;

    const auto sessions = rtsp_stream::session_snapshot({});
    request.occupancy.app_running = proc.running() > 0;
    request.occupancy.streams_active = sessions.active_sessions > 0;
    request.occupancy.launch_pending = sessions.pending_sessions > 0;
    request.occupancy.browser_capture = browser_stream::capture_active();
    request.occupancy.profile_service = multiseat::installed_profile_service() != nullptr;
    request.cancelled = std::move(cancelled);
    request.others_now = [](std::string &reason) {
      return prelaunch_other_sessions_now(reason);
    };
    request.capture_ready = [selection](std::string &reason) {
      // Typed session records may already describe the new desktop while an old process answer
      // (or a genuinely retiring Game Mode process) still says Game Mode. Converge here, inside
      // the owned transition's existing deadline and its fresh before/after desktop observations.
      // The caller-thread scan also fences out older background refreshes before hand-off.
      try {
        if (platf::game_mode_host::session_live_fresh()) {
          reason = "Steam Game Mode processes have not finished leaving the host.";
          return false;
        }
      } catch (const std::exception &) {
        reason = "Whether Steam Game Mode processes have ended could not be read.";
        return false;
      }
      {
        std::lock_guard lock {prelaunch_capture_ready_mutex};
        if (prelaunch_capture_ready_for_tests) return prelaunch_capture_ready_for_tests(selection, reason);
      }
      return stream_display_policy::selection_valid_fresh(selection, reason);
    };

    auto outcome = prelaunch::coordinator().run(request);
    if (!outcome.proceed()) {
      launch_failure::refuse(outcome.status, outcome.code, outcome.message, outcome.action);
    }
    BOOST_LOG(info) << "prelaunch: ["sv << app.name << "] entry="sv << prelaunch::name(entry)
                    << " state="sv << prelaunch::name(outcome.state)
                    << (outcome.code.empty() ? std::string {} : " code=" + outcome.code)
                    << " cancellation_transport="sv << (request.cancelled ? "launch"sv : "unsupported"sv);
    return outcome;
  }

  int refuse_app_launch_as_before_launch(const ctx_t &app, const launch_selection_request_t &request) {
    using verdict = stream_display_policy::app_launch_as_t::verdict_e;
    const auto pin = stream_display_policy::resolve_app_launch_as(app.launch_as, request.client_named_selection);
    if (pin.verdict == verdict::not_a_launch_mode) {
      return refuse_launch_as_unavailable(app, launch_as_invalid_reason(app.launch_as));
    }
    if (pin.verdict == verdict::follow || request.watch_only) return 0;
    if (platf::game_mode_host::session_live()) {
      return refuse_launch_as_unavailable(app, std::string {game_mode_launch_as_reason});
    }
    // A stale cached catalogue can make a client pick another mode. Report the
    // pin's actual inability first, before diagnosing a conflicting choice.
    std::string reason;
    if (!stream_display_policy::selection_valid_fresh(pin.selection, reason)) {
      return refuse_launch_as_unavailable(app, std::move(reason));
    }
    if (pin.verdict == verdict::conflict) {
      return launch_failure::refuse(409, "app_launch_mode_pinned",
        "This app is set to launch as " + stream_display_policy::label_for_selection(pin.selection) +
          " on the host, and this launch asked for " + stream_display_policy::label_for_selection(request.client_named_selection) + ".",
        "Launch it again without choosing a mode, or change Launch as for this app in the Polaris console.");
    }
    return 0;
  }

  launch_selection_t resolve_launch_selection_for_app(const ctx_t &app, const launch_selection_request_t &request) {
    if (const auto refusal = refuse_app_launch_as_before_launch(app, request)) return {{}, false, refusal};
    const auto pin = stream_display_policy::resolve_app_launch_as(app.launch_as, request.client_named_selection);
    using verdict = stream_display_policy::app_launch_as_t::verdict_e;
    if (pin.verdict == verdict::pinned || pin.verdict == verdict::conflict) {
      // Only a watcher can reach a conflict here; it follows the already
      // admitted owner generation rather than selecting a different topology.
      return {pin.selection, true, 0};
    }
    auto requested = request.requested_selection;
    const auto selection = requested.empty() ? stream_display_policy::host_default_selection() : requested;
    const bool mirror_app = app.launch_as == stream_display_policy::k_desktop_display &&
      !(selection == stream_display_policy::k_desktop_takeover ||
        (!request.client_named_selection.empty() && stream_display_policy::desktop_mirror_yields_to_selection(selection)));
    const auto resolved = stream_display_policy::host_default_launch_selection({
      .requested_selection = requested,
      .mirror_desktop = request.mirror_desktop || mirror_app ||
        (!request.watch_only && platf::game_mode_host::session_live()),
      .launch_virtual_display = request.launch_virtual_display,
      .virtual_display_user_locked = request.virtual_display_user_locked,
      .host_provides_private_display = stream_display_policy::host_default_provides_private_display(),
    });
    const auto effective = resolved.empty() ? stream_display_policy::configured_selection() : resolved;
    if (!request.watch_only && effective == stream_display_policy::k_host_virtual_display) {
      const auto ready = virtual_display::host_stream_readiness(true);
      if (!ready.available) return {{}, false, launch_failure::refuse(503,
        "host_virtual_display_capture_unavailable", ready.reason,
        "Choose Mirror Desktop or Private Stream, or make the selected Host Virtual Display provider available.")};
    }
    return {resolved, false, 0};
  }


  int prepare_host_virtual_capture_for_launch(const ctx_t &app, const launch_selection_t &selection, bool watch_only) {
    if (watch_only || selection.selection != stream_display_policy::k_host_virtual_display) return 0;
    const auto ready = virtual_display::prepare_host_stream_capture();
    if (ready.available) return 0;
    if (selection.pinned) return refuse_launch_as_unavailable(app, ready.reason);
    return launch_failure::refuse(503, "host_virtual_display_capture_unavailable", ready.reason,
      "Choose Mirror Desktop or Private Stream, or repair the named Host Virtual Display capture provider.");
  }

  void apply_app_display_semantics(
    const proc::ctx_t &app,
    rtsp_stream::launch_session_t &launch_session
  ) {
    prelaunch::note_stage("semantics");
    // A host in Steam Game Mode has one screen, and it is the Game Mode screen. There is no
    // desktop to build a private display beside, and the Steam that is running IS the session:
    // a Private Stream would first have to close it, which ends Game Mode for whoever is
    // holding the device. So every stream from a Game Mode host is a stream of that screen,
    // whatever mode was asked for, and a launch is handed to the Steam that is already there.
    if (platf::game_mode_host::session_live()) {
      if (!launch_session.mirror_desktop) {
        BOOST_LOG(info) << "game_mode: the host is in Steam Game Mode, so this stream shows the Game Mode screen"sv;
      }
      launch_session.mirror_desktop = true;
      launch_session.virtual_display = false;
      return;
    }
    if (!app_desktop_mirror_applies(app, launch_session)) {
      return;
    }
    launch_session.mirror_desktop = true;
    launch_session.virtual_display = false;
  }

  bool streaming_launch_requests_private_family(
    bool headless_mode,
    bool use_cage_compositor,
    std::string_view stream_mode,
    std::string_view private_runtime
  ) {
    // labwc private stream is (headless + cage). Gamescope is also a
    // private-family session that owns its own display and must not share
    // the host desktop, but it reaches its cage through a separate
    // stream_mode/private_runtime signal (execute_impl OR-s gamescope onto
    // use_cage_compositor at session start). Without counting it here, a
    // gamescope launch was classified as a desktop stream: the desktop Steam
    // drain/refuse policy never ran, so the game's `steam steam://` URI was
    // forwarded to the running desktop Steam singleton and never reached the
    // session.
    if (headless_mode && use_cage_compositor) {
      return true;
    }
    return stream_mode == "gamescope_stream" || private_runtime == "gamescope";
  }

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy(
    bool private_stream_requested,
    bool mirror_desktop_explicit,
    const proc::ctx_t &app,
    bool desktop_steam_active,
    bool active_desktop_game
  ) {
    return resolve_desktop_launch_safety_policy(
      private_stream_requested,
      mirror_desktop_explicit,
      false,
      app,
      desktop_steam_active,
      active_desktop_game
    );
  }

  desktop_launch_safety_policy_t game_mode_launch_safety_policy() {
    // A host in Steam Game Mode has one screen and one Steam, and both belong to the session. There
    // is no private stream to offer and no desktop Steam to close, so there is nothing to ask the
    // player: the launch goes to that Steam and the stream shows that screen. Reporting the session's
    // Steam as "desktop Steam" made clients offer to close it.
    desktop_launch_safety_policy_t policy;
    policy.desktopSteamActive = false;
    policy.physicalDisplayRisk = false;
    policy.canLaunchPrivateStream = false;
    policy.canMirrorDesktop = true;
    policy.canForceCloseDesktopSteamForPrivateStream = false;
    policy.recommendedAction = "mirror_desktop";
    policy.privateStreamUnavailableReason = "Steam Game Mode is running, so this stream shows the Game Mode screen.";
    return policy;
  }

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy(
    bool private_stream_requested,
    bool mirror_desktop_explicit,
    bool force_private_after_desktop_steam_shutdown,
    const proc::ctx_t &app,
    bool desktop_steam_active,
    bool active_desktop_game
  ) {
    if (platf::game_mode_host::session_live()) {
      return game_mode_launch_safety_policy();
    }
    return resolve_desktop_launch_safety_policy_impl(
      private_stream_requested,
      mirror_desktop_explicit,
      context_uses_steam(app),
      desktop_steam_active,
      active_desktop_game,
      force_private_after_desktop_steam_shutdown
    );
  }

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_after_shutdown(
    const proc::ctx_t &app,
    bool active_desktop_game
  ) {
    return resolve_desktop_launch_safety_policy(
      true,
      false,
      false,
      app,
      desktop_steam_client_active_impl(),
      active_desktop_game
    );
  }

  nlohmann::json desktop_launch_safety_policy_to_json(const desktop_launch_safety_policy_t &policy) {
    return {
      {"desktopSteamActive", policy.desktopSteamActive},
      {"physicalDisplayRisk", policy.physicalDisplayRisk},
      {"canLaunchPrivateStream", policy.canLaunchPrivateStream},
      {"canMirrorDesktop", policy.canMirrorDesktop},
      {"canForceCloseDesktopSteamForPrivateStream", policy.canForceCloseDesktopSteamForPrivateStream},
      {"recommendedAction", policy.recommendedAction},
      {"privateStreamUnavailableReason", policy.privateStreamUnavailableReason},
      {"forcePrivateStreamLabel", policy.forcePrivateStreamLabel},
      {"desktopGameDetection", "polaris_running_app_only"},
    };
  }

  bool desktop_steam_client_active() {
    return desktop_steam_client_active_impl();
  }

  namespace {
    bool doctor_steam_shutdown_required(
      bool desktop_steam_active,
      bool steam_singleton_active
    ) {
      return desktop_steam_active || steam_singleton_active;
    }
  }

  bool request_desktop_steam_shutdown_for_private_stream() {
#ifdef POLARIS_TESTS
    auto *steam_double = desktop_steam_double.load();
    if (steam_double) {
      ++steam_double->close_requests;
    }
#endif
    // Under Game Mode the running Steam is the session itself. Closing it ends Game Mode for
    // whoever is holding the device, so nothing that reaches this function may do it there:
    // not a forced Private Stream, not a per-app setting, not Doctor.
    if (platf::game_mode_host::session_live()) {
      BOOST_LOG(warning) << "process: refusing to close Steam because it is running Steam Game Mode on this host";
      return false;
    }
#ifdef POLARIS_TESTS
    if (steam_double) {
      if (steam_double->closes_when_asked) {
        steam_double->running = false;
      }
      return !steam_double->running;
    }
#endif
    std::optional<std::string> home_env;
    if (const char *home = getenv("HOME"); home != nullptr && *home != '\0') {
      home_env = home;
    }
    const auto account_home = account_home_directory();
    const auto account_home_value = account_home.empty() ?
      std::nullopt : std::optional<std::string> {account_home};
    const auto pipe_path = steam_instance_pipe_path(home_env, account_home_value);
    if (!pipe_path) {
      BOOST_LOG(warning) << "process: cannot determine Steam singleton path; refusing Steam shutdown handoff";
      return false;
    }

    const auto remote_path = steam_remote_command_path(home_env, account_home_value);
    if (!remote_path || access(remote_path->c_str(), X_OK) != 0) {
      BOOST_LOG(warning) << "process: Steam forwarding client is unavailable; refusing Steam shutdown handoff";
      return false;
    }
    // Leaving Game Mode can expose Desktop Steam before its command receiver
    // exists. One early nonblocking forward is lost; waiting afterwards cannot
    // deliver it. Wait before the single request, sharing the original budget
    // with final process/FIFO quiescence rather than adding another timeout.
    const auto shutdown_deadline = steam_shutdown_clock_t::now() + 10s;
    const steam_shutdown_clock_t::duration poll_interval = 100ms;
    bool readiness_wait_logged = false;
    while (desktop_steam_client_active_impl() && !steam_instance_pipe_listener_active(*pipe_path)) {
      if (platf::game_mode_host::session_live_fresh()) {
        BOOST_LOG(warning) << "process: Game Mode returned while waiting for Steam's command receiver; refusing shutdown";
        return false;
      }
      const auto current = steam_shutdown_clock_t::now();
      if (current >= shutdown_deadline) {
        BOOST_LOG(warning) << "process: Steam command receiver was not ready before the shutdown deadline; no request sent";
        return false;
      }
      if (!readiness_wait_logged) {
        BOOST_LOG(info) << "process: waiting for the starting Desktop Steam command receiver before the single shutdown request";
        readiness_wait_logged = true;
      }
      std::this_thread::sleep_for(std::min(poll_interval, shutdown_deadline - current));
    }
    // The cached mode answer can predate the wait. A returning Game Mode Steam
    // must never receive the delayed desktop shutdown request.
    if (platf::game_mode_host::session_live_fresh()) {
      BOOST_LOG(warning) << "process: refusing delayed Steam shutdown because Game Mode is running";
      return false;
    }
    if (steam_shutdown_clock_t::now() >= shutdown_deadline) {
      BOOST_LOG(warning) << "process: Steam shutdown readiness exhausted the original deadline; no request sent";
      return false;
    }
    // The singleton can disappear after admission. The forwarding client can
    // only deliver -shutdown; unlike the Steam launcher it cannot bootstrap a
    // replacement when that happens. The same process/FIFO wait decides success.
    BOOST_LOG(info) << "process: explicit request closing active Steam client before protected configuration change using no-launch forwarding client [" << *remote_path << "]";
    auto env = boost::this_process::environment();
    std::error_code ec;
    boost::filesystem::path working_dir {home_env.value_or(account_home)};
    auto child = run_steam_remote_shutdown_without_launch(*remote_path, working_dir, env, nullptr, ec);
    if (ec) {
      BOOST_LOG(warning) << "process: Steam shutdown command failed: " << ec.message();
      return false;
    }
    const bool quiescent = wait_for_desktop_steam_quiescence(
      []() {
        return desktop_steam_client_active_impl();
      },
      [pipe_path]() {
        return steam_instance_singleton_released(*pipe_path);
      },
      []() {
        return steam_shutdown_clock_t::now();
      },
      [](steam_shutdown_clock_t::duration duration) {
        std::this_thread::sleep_for(duration);
      },
      10s,
      100ms,
      shutdown_deadline
    );
    // Observe an available exit result without adding a wait or treating it as
    // delivery proof. The process/FIFO/process predicate still decides success.
    std::error_code status_error;
    const bool forwarding_running = child.running(status_error);
    if (status_error) {
      BOOST_LOG(info) << "process: Steam forwarding client exit status unavailable: " << status_error.message();
    } else if (forwarding_running) {
      BOOST_LOG(info) << "process: Steam forwarding client is still running after the shutdown observation";
    } else {
      BOOST_LOG(info) << "process: Steam forwarding client exit status=" << child.exit_code();
    }
    child.detach();
    if (!quiescent) {
      BOOST_LOG(warning) << "process: Steam client did not reach process/FIFO quiescence before shutdown deadline";
    }
    return quiescent;
  }

  bool ensure_steam_client_quiescent_for_doctor() {
    const auto pipe_path = steam_instance_pipe_path();
    if (!pipe_path) {
      BOOST_LOG(warning) << "process: cannot determine Steam singleton path; refusing Doctor Steam Input mutation";
      return false;
    }

    const bool desktop_active = desktop_steam_client_active_impl();
    const bool singleton_active = steam_instance_pipe_listener_active(*pipe_path);
    if (!doctor_steam_shutdown_required(desktop_active, singleton_active)) {
      return true;
    }

    return request_desktop_steam_shutdown_for_private_stream();
  }
#endif

#if defined(POLARIS_TESTS) && defined(__linux__)
  bool doctor_steam_shutdown_required_for_tests(
    bool desktop_steam_active,
    bool steam_singleton_active
  ) {
    return doctor_steam_shutdown_required(desktop_steam_active, steam_singleton_active);
  }

  std::optional<std::string> resolve_nested_gamescope_session_target_for_tests(
    bool gamescope_stream_session,
    const proc::ctx_t &app
  ) {
    auto target = resolve_nested_gamescope_session_target(gamescope_stream_session, app);
    if (!target.eligible) {
      return std::nullopt;
    }
    return target.appid;
  }

  bool private_runtime_steam_integration_for_tests(const proc::ctx_t &app) {
    return context_uses_steam(app);
  }

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_for_tests(
    bool private_stream_requested,
    bool mirror_desktop_explicit,
    bool app_uses_steam,
    bool desktop_steam_active,
    bool active_desktop_game,
    bool force_private_after_desktop_steam_shutdown
  ) {
    return resolve_desktop_launch_safety_policy_impl(
      private_stream_requested,
      mirror_desktop_explicit,
      app_uses_steam,
      desktop_steam_active,
      active_desktop_game,
      force_private_after_desktop_steam_shutdown
    );
  }

  steam_shutdown_quiescence_test_result_t run_steam_shutdown_quiescence_scenario_for_tests(
    const std::vector<bool> &process_active_observations,
    const std::vector<bool> &fifo_listener_observations,
    std::chrono::milliseconds timeout,
    std::chrono::milliseconds poll_interval
  ) {
    std::size_t process_index = 0;
    std::size_t fifo_index = 0;
    auto current = steam_shutdown_clock_t::time_point {};
    steam_shutdown_quiescence_test_result_t result;

    const auto next_observation = [](
      const std::vector<bool> &observations,
      std::size_t &index,
      bool fallback
    ) {
      if (observations.empty()) {
        return fallback;
      }
      const auto value = observations[std::min(index, observations.size() - 1)];
      ++index;
      return value;
    };

    result.quiescent = wait_for_desktop_steam_quiescence(
      [&]() {
        ++result.process_checks;
        return next_observation(process_active_observations, process_index, true);
      },
      [&]() {
        ++result.fifo_checks;
        return !next_observation(fifo_listener_observations, fifo_index, true);
      },
      [&]() {
        return current;
      },
      [&](steam_shutdown_clock_t::duration duration) {
        current += duration;
      },
      timeout,
      poll_interval
    );
    result.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      current.time_since_epoch()
    );
    return result;
  }

  retained_steam_shutdown_test_result_t run_retained_steam_shutdown_scenario_for_tests(
    retained_steam_shutdown_scenario_e scenario
  ) {
    retained_steam_shutdown_test_result_t result;
    auto env = boost::this_process::environment();
    std::optional<retained_steam_shutdown_t> claim {retained_steam_shutdown_t {
      .command = "steam -shutdown",
      .pipe_path = "/tmp/polaris-test-steam.pipe",
      .remote_path = "/tmp/polaris-test-steam-remote",
      .working_dir = "/tmp",
      .env = std::move(env),
      .timeout = 1s,
    }};

    std::vector<bool> listener_observations;
    bool remote_available = true;
    steam_remote_shutdown_dispatch_result_t dispatch_result;
    bool released = true;
    bool retry_after_failure = false;

    switch (scenario) {
      case retained_steam_shutdown_scenario_e::listener_absent:
        listener_observations = {false};
        break;
      case retained_steam_shutdown_scenario_e::helper_missing:
        listener_observations = {true};
        remote_available = false;
        break;
      case retained_steam_shutdown_scenario_e::dispatch_error:
        listener_observations = {true};
        dispatch_result.launch_error = true;
        break;
      case retained_steam_shutdown_scenario_e::dispatch_timeout:
        listener_observations = {true};
        dispatch_result.timed_out = true;
        break;
      case retained_steam_shutdown_scenario_e::delivery_failed_listener_retained:
        listener_observations = {true, true};
        dispatch_result.exit_code = 1;
        break;
      case retained_steam_shutdown_scenario_e::target_exited_during_delivery:
        listener_observations = {true, false};
        dispatch_result.exit_code = 1;
        break;
      case retained_steam_shutdown_scenario_e::delivered_and_released:
        listener_observations = {true};
        break;
      case retained_steam_shutdown_scenario_e::delivered_release_timeout:
        listener_observations = {true};
        released = false;
        break;
      case retained_steam_shutdown_scenario_e::retry_after_helper_failure_then_listener_released:
        listener_observations = {true, false};
        remote_available = false;
        retry_after_failure = true;
        break;
    }

    std::size_t listener_index = 0;
    const auto listener_active = [&](const std::string &) {
      ++result.listener_checks;
      const auto index = std::min(listener_index, listener_observations.size() - 1);
      ++listener_index;
      return listener_observations[index];
    };
    const auto attempt = [&]() {
      ++result.attempts;
      return resolve_retained_steam_shutdown_claim(
        claim,
        listener_active,
        [&](const std::string &) {
          return remote_available;
        },
        [&](const retained_steam_shutdown_t &) {
          ++result.dispatch_calls;
          return dispatch_result;
        },
        [&](const std::string &) {
          ++result.release_waits;
          return released;
        }
      );
    };

    result.complete = attempt();
    if (retry_after_failure) {
      remote_available = true;
      result.complete = attempt();
    }
    result.retained = claim.has_value();
    return result;
  }

  private_steam_graceful_shutdown_test_result_t run_private_steam_graceful_shutdown_scenario_for_tests(
    bool app_stop_dispatched,
    bool app_quiescent,
    bool request_dispatched,
    bool exact_root_exited
  ) {
    private_steam_graceful_shutdown_test_result_t result;
    ++result.app_stop_calls;
    if (!app_stop_dispatched) {
      return result;
    }
    ++result.app_wait_calls;
    if (!app_quiescent) {
      return result;
    }
    result.root_exited = attempt_session_owned_steam_graceful_shutdown(
      [&]() {
        ++result.request_calls;
        return request_dispatched;
      },
      [&]() {
        ++result.wait_calls;
        return exact_root_exited;
      }
    );
    return result;
  }

  bool terminate_session_owned_steam_app_lineage_for_tests(
    const ctx_t &app,
    std::string_view session_instance_id
  ) {
    return terminate_session_owned_steam_app_lineage(app, session_instance_id);
  }

  private_steam_app_stop_test_result_t stop_session_owned_steam_app_lineage_for_tests(
    const ctx_t &app,
    std::string_view session_instance_id,
    std::function<int(pid_t)> request_close,
    std::chrono::milliseconds close_timeout,
    std::chrono::milliseconds sigterm_timeout,
    std::chrono::milliseconds sigterm_after_close_timeout
  ) {
    private_steam_app_stop_outcome_t outcome;
    private_steam_app_stop_test_result_t result;
    result.drained = terminate_session_owned_steam_app_lineage(
      app,
      session_instance_id,
      request_close,
      {},
      private_steam_app_stop_timeouts_t {close_timeout, sigterm_timeout, sigterm_after_close_timeout},
      &outcome
    );
    result.path = outcome.path;
    result.windows_asked = outcome.windows_asked;
    return result;
  }

  std::chrono::milliseconds private_steam_stop_budget_for_tests() {
    return private_steam_stop_budget;
  }

  std::chrono::milliseconds private_steam_stop_budget_clamp_for_tests(
    std::chrono::milliseconds remaining,
    std::chrono::milliseconds timeout
  ) {
    return clamp_to_budget(remaining, timeout);
  }

  private_app_stop_test_result_t stop_private_session_apps_for_tests(
    std::string_view session_instance_id,
    pid_t supervisor_pid,
    const std::filesystem::path &runtime_dir,
    bool immediate,
    int timing_divisor,
    std::function<int(const std::function<bool(pid_t)> &asks_host_pid)> request_close,
    const std::optional<std::filesystem::path> &held_image
  ) {
    private_app_stop_test_result_t result;
    const auto supervisor_start = proc_start_time_ticks(supervisor_pid);
    if (!supervisor_start) {
      return result;
    }
    private_app_stop_request_t request;
    request.session_instance_id = std::string {session_instance_id};
    request.supervisor = {supervisor_pid, *supervisor_start};
    request.immediate = immediate;
    request.runtime_dir = runtime_dir;
    request.held_image = held_image;
    auto &timings = request.timings;
    const auto divisor = std::max(1, timing_divisor);
    for (auto *timing : {&timings.budget, &timings.close_request, &timings.close_wait_floor, &timings.exit_timeout_ceiling, &timings.sigterm, &timings.sigterm_after_close, &timings.immediate_sigterm, &timings.sigkill_wait, &timings.left_settle, &timings.launcher_settle, &timings.launcher_quit, &timings.backstop_wait, &timings.mount_first_wait, &timings.mount_last_wait}) {
      *timing /= divisor;
    }
    if (request_close) {
      request.request_close = [request_close](private_session_attach::window_owner_test_t owners, std::chrono::milliseconds) {
        private_session_attach::close_request_result_t asked;
        asked.status = private_session_attach::probe_status_e::ok;
        asked.windows_asked = request_close([&owners](pid_t pid) {
          return owners.host_pid && owners.host_pid(static_cast<std::uint32_t>(pid));
        });
        return asked;
      };
    }
    const auto report = stop_private_session_apps(request);
    result.acted = report.acted;
    result.path = report.stop.path;
    result.windows_asked = report.outcome.windows_asked;
    for (const auto &launcher : report.outcome.launchers) {
      result.launcher_paths.push_back(launcher.path);
    }
    result.drained = report.outcome.drained;
    result.elapsed = report.outcome.elapsed;
    result.sigterm = report.signalled_sigterm;
    result.sigkill = report.signalled_sigkill;
    result.mount_first = report.mount_first;
    result.mount_rest = report.mount_rest;
    return result;
  }

  bool steam_launch_cmdline_matches_appid_for_tests(
    std::string_view cmdline,
    std::string_view appid
  ) {
    return steam_launch_cmdline_matches_appid(cmdline, appid);
  }

  std::optional<std::string> steam_instance_pipe_path_for_tests(
    const std::optional<std::string> &home_env,
    const std::optional<std::string> &account_home
  ) {
    return steam_instance_pipe_path(home_env, account_home);
  }

  std::optional<std::string> steam_remote_command_path_for_tests(
    const std::optional<std::string> &home_env,
    const std::optional<std::string> &account_home
  ) {
    return steam_remote_command_path(home_env, account_home);
  }

  bool desktop_steam_client_process_for_tests(std::string_view comm,
                                               std::string_view argv0_path,
                                               std::string_view cmdline,
                                               std::string_view status,
                                               std::string_view environ) {
    return is_active_desktop_steam_client_process(comm, argv0_path, cmdline, status) &&
           !proc_environ_is_polaris_private_session(environ);
  }

  bool steam_instance_pipe_listener_active_for_tests(const std::string &pipe_path) {
    return steam_instance_pipe_listener_active(pipe_path);
  }

  bool desktop_steam_proc_open_error_fails_closed_for_tests() {
    const auto previous = forced_desktop_steam_proc_open_error;
    auto restore = util::fail_guard([previous]() {
      forced_desktop_steam_proc_open_error = previous;
    });
    forced_desktop_steam_proc_open_error = true;
    return desktop_steam_client_active_impl();
  }

  bool desktop_steam_proc_enumeration_error_fails_closed_for_tests() {
    const auto previous = forced_proc_directory_enumeration_error;
    auto restore = util::fail_guard([previous]() {
      forced_proc_directory_enumeration_error = previous;
    });
    forced_proc_directory_enumeration_error = true;
    return desktop_steam_client_active_impl();
  }

  bool desktop_steam_proc_read_error_fails_closed_for_tests(pid_t forced_pid) {
    const auto previous_error_pid = forced_desktop_steam_proc_read_error_pid;
    const auto previous_only_pid = forced_desktop_steam_scan_only_pid;
    auto restore = util::fail_guard([previous_error_pid, previous_only_pid]() {
      forced_desktop_steam_proc_read_error_pid = previous_error_pid;
      forced_desktop_steam_scan_only_pid = previous_only_pid;
    });
    forced_desktop_steam_proc_read_error_pid = forced_pid;
    forced_desktop_steam_scan_only_pid = forced_pid;
    return desktop_steam_client_active_impl();
  }

  bool desktop_steam_proc_environ_read_error_fails_closed_for_tests(pid_t forced_pid) {
    const auto previous_error_pid = forced_desktop_steam_proc_environ_read_error_pid;
    const auto previous_only_pid = forced_desktop_steam_scan_only_pid;
    auto restore = util::fail_guard([previous_error_pid, previous_only_pid]() {
      forced_desktop_steam_proc_environ_read_error_pid = previous_error_pid;
      forced_desktop_steam_scan_only_pid = previous_only_pid;
    });
    forced_desktop_steam_proc_environ_read_error_pid = forced_pid;
    forced_desktop_steam_scan_only_pid = forced_pid;
    return desktop_steam_client_active_impl();
  }

  bool desktop_steam_proc_scan_only_pid_for_tests(pid_t forced_pid) {
    const auto previous_only_pid = forced_desktop_steam_scan_only_pid;
    auto restore = util::fail_guard([previous_only_pid]() {
      forced_desktop_steam_scan_only_pid = previous_only_pid;
    });
    forced_desktop_steam_scan_only_pid = forced_pid;
    return desktop_steam_client_active_impl();
  }

  void set_desktop_steam_double_for_tests(desktop_steam_double_t *steam) {
    desktop_steam_double.store(steam);
  }

  bool cage_mangohud_allowed_for_session_for_tests(const proc::ctx_t &app,
                                                   bool use_cage_compositor,
                                                   bool requested_headless) {
    return cage_mangohud_allowed_for_session(app, use_cage_compositor, requested_headless);
  }

  bool should_skip_steam_shutdown_undo_after_cage_cleanup_for_tests(
    const proc::cmd_t &cmd,
    bool use_cage_compositor
  ) {
    return should_skip_steam_shutdown_undo_after_cage_cleanup(cmd, use_cage_compositor);
  }

  bool should_skip_steam_stop_undo_in_game_mode_for_tests(
    const proc::cmd_t &cmd,
    bool game_mode_session_live
  ) {
    return should_skip_steam_stop_undo_in_game_mode(cmd, game_mode_session_live);
  }

  std::string game_mode_title_to_remember_for_tests(
    std::string_view appid,
    bool game_mode_session_live,
    bool already_running
  ) {
    return game_mode_title_to_remember(appid, game_mode_session_live, already_running);
  }

  std::vector<std::string> game_mode_detached_commands_for_tests(
    const std::vector<std::string> &detached,
    const std::string &appid,
    bool title_already_open
  ) {
    return game_mode_detached_commands(detached, appid, title_already_open);
  }

  bool should_close_game_mode_title_for_tests(
    std::string_view launched_appid,
    bool game_mode_session_live,
    bool session_ended_on_request
  ) {
    return should_close_game_mode_title(launched_appid, game_mode_session_live, session_ended_on_request);
  }

#ifdef __linux__
  bool game_mode_replaced_paused_topology_for_tests(
    bool game_mode_session_live,
    std::string_view requested_topology,
    std::string_view paused_topology
  ) {
    return game_mode_replaced_paused_topology(game_mode_session_live, requested_topology, paused_topology);
  }
#endif

  bool should_forward_steam_shutdown_undo_without_launch_for_tests(
    const proc::ctx_t &app,
    const proc::cmd_t &cmd,
    bool use_cage_compositor
  ) {
    return should_forward_steam_shutdown_undo_without_launch(
      app,
      cmd,
      use_cage_compositor
    );
  }

  bool should_terminate_session_owned_steam_before_cage_stop_for_tests(
    const proc::ctx_t &app,
    bool session_owned_cage,
    bool session_generation_available,
    bool session_owned_steam_client_active,
    bool unowned_steam_client_active,
    bool ownership_capture_complete
  ) {
    return should_terminate_session_owned_steam_before_cage_stop(
      app,
      session_owned_cage,
      session_generation_available,
      session_owned_steam_client_active,
      unowned_steam_client_active,
      ownership_capture_complete
    );
  }

  bool should_request_session_owned_steam_graceful_shutdown_for_tests(
    bool ownership_capture_complete,
    std::size_t root_count,
    std::size_t launcher_root_count,
    std::size_t unowned_count,
    bool request_available
  ) {
    return should_request_session_owned_steam_graceful_shutdown(
      ownership_capture_complete,
      root_count,
      launcher_root_count,
      unowned_count,
      request_available
    );
  }

  bool steam_shutdown_process_is_unowned_active_for_tests(
    std::string_view comm,
    std::string_view argv0_path,
    std::string_view cmdline,
    std::string_view status,
    std::string_view environ,
    std::string_view session_instance_id
  ) {
    return steam_shutdown_process_is_unowned_active(
      comm, argv0_path, cmdline, status, environ, session_instance_id
    );
  }

  bool isolated_session_environ_matches_for_tests(
    std::string_view environ,
    std::string_view session_instance_id
  ) {
    return proc_environ_matches_isolated_session(environ, session_instance_id);
  }

  bool session_instance_environment_is_child_only_for_tests(
    std::string_view session_instance_id
  ) {
    constexpr auto key = "POLARIS_SESSION_INSTANCE_ID";
    const auto original = copy_env_var(key);
    platf::unset_env(key);

    boost::process::v1::environment env = boost::this_process::environment();
    std::unordered_set<std::string> tracked_keys;
    set_child_only_session_env_var(
      env,
      tracked_keys,
      key,
      std::string {session_instance_id}
    );

    const bool child_has_exact_value = env[key].to_string() == session_instance_id;
    const bool parent_is_untouched = std::getenv(key) == nullptr;
    const bool key_is_tracked = tracked_keys.contains(key);
    restore_env_var(key, original);
    return child_has_exact_value && parent_is_untouched && key_is_tracked;
  }

  std::optional<std::uint64_t> proc_start_time_from_stat_for_tests(std::string_view stat) {
    return proc_start_time_from_stat(stat);
  }

  bool proc_group_session_from_stat_matches_for_tests(std::string_view stat, pid_t process_group, pid_t session) {
    const auto parsed = proc_group_session_from_stat(stat);
    return parsed && parsed->process_group == process_group && parsed->session == session;
  }

  bool steam_pidfd_capture_identity_matches_for_tests(
    std::optional<std::uint64_t> before,
    std::optional<std::uint64_t> after
  ) {
    return steam_pidfd_capture_identity_matches(before, after);
  }

  bool terminate_gamescope_attached_clients_for_tests(
    const std::string &steam_appid,
    pid_t forced_reused_pid,
    pid_t forced_unreadable_pid,
    pid_t forced_empty_environ_pid
  ) {
    const auto previous_reused = forced_reused_gamescope_attached_pid;
    const auto previous_unreadable = forced_unreadable_gamescope_attached_pid;
    const auto previous_empty = forced_empty_isolated_session_environ_pid;
    const auto previous_empty_failures = forced_empty_isolated_session_environ_failures_remaining;
    auto restore = util::fail_guard([previous_reused, previous_unreadable, previous_empty, previous_empty_failures]() {
      forced_reused_gamescope_attached_pid = previous_reused;
      forced_unreadable_gamescope_attached_pid = previous_unreadable;
      forced_empty_isolated_session_environ_pid = previous_empty;
      forced_empty_isolated_session_environ_failures_remaining = previous_empty_failures;
    });
    forced_reused_gamescope_attached_pid = forced_reused_pid;
    forced_unreadable_gamescope_attached_pid = forced_unreadable_pid;
    forced_empty_isolated_session_environ_pid = forced_empty_environ_pid;
    forced_empty_isolated_session_environ_failures_remaining =
      forced_empty_environ_pid > 0 ? 1 : 0;
    return terminate_gamescope_attached_session_clients(steam_appid, "gamescope-attached-test");
  }

  bool terminate_pid_with_pidfd_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout
  ) {
    int open_error = 0;
    auto handle = open_process_pidfd(pid, open_error);
    if (!handle) {
      return false;
    }
    std::vector<pidfd_handle_t> handles;
    handles.emplace_back(std::move(*handle));
    return terminate_pidfds(handles, graceful_timeout, kill_timeout, "test process"sv);
  }

  bool terminate_pid_with_pidfd_after_wait_entry_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout,
    std::atomic<bool> &wait_entered
  ) {
    const auto previous = pidfd_wait_entered_for_tests;
    auto restore = util::fail_guard([previous]() {
      pidfd_wait_entered_for_tests = previous;
    });
    pidfd_wait_entered_for_tests = &wait_entered;
    return terminate_pid_with_pidfd_for_tests(pid, graceful_timeout, kill_timeout);
  }

  bool terminate_pid_with_forced_zero_poll_eintr_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout,
    int forced_interruptions,
    std::chrono::milliseconds interruption_delay
  ) {
    const auto previous_interruptions = forced_pidfd_zero_poll_interruptions;
    const auto previous_delay = forced_pidfd_zero_poll_interruption_delay;
    forced_pidfd_zero_poll_interruptions = forced_interruptions;
    forced_pidfd_zero_poll_interruption_delay = interruption_delay;
    auto restore_fault = util::fail_guard([previous_interruptions, previous_delay]() {
      forced_pidfd_zero_poll_interruptions = previous_interruptions;
      forced_pidfd_zero_poll_interruption_delay = previous_delay;
    });
    return terminate_pid_with_pidfd_for_tests(pid, graceful_timeout, kill_timeout);
  }

  bool terminate_exact_generation_processes_for_tests(std::string_view session_instance_id) {
    return terminate_isolated_session_processes(session_instance_id, "during exact-generation test"sv);
  }

  bool terminate_fenced_exact_generation_processes_for_tests(
    std::string_view session_instance_id,
    const std::optional<std::string> &session_cgroup
  ) {
    return terminate_isolated_session_processes(session_instance_id, "during fenced exact-generation test"sv, nullptr, std::chrono::milliseconds(2s), nullptr, session_cgroup);
  }

  exact_generation_sweep_test_result_t exact_generation_sweep_for_tests(
    std::string_view session_instance_id,
    const std::optional<std::string> &session_cgroup,
    pid_t session_member_pid,
    const std::set<pid_t> &recorded_flatpak_sandboxes
  ) {
    const auto previous_member = forced_session_cgroup_member_pid;
    const auto previous_sandboxes = forced_flatpak_sandbox_pids_for_tests;
    auto restore = util::fail_guard([previous_member, previous_sandboxes]() {
      forced_session_cgroup_member_pid = previous_member;
      forced_flatpak_sandbox_pids_for_tests = previous_sandboxes;
    });
    forced_session_cgroup_member_pid = session_member_pid;
    forced_flatpak_sandbox_pids_for_tests = &recorded_flatpak_sandboxes;
    isolated_sweep_report_t sweep;
    exact_generation_sweep_test_result_t result;
    result.complete = terminate_isolated_session_processes(
      session_instance_id,
      "during exact-generation sweep test"sv,
      nullptr,
      std::chrono::milliseconds(2s),
      &sweep,
      session_cgroup
    );
    result.capture_complete = sweep.capture_complete;
    result.sandboxes_remained = sweep.sandboxes_remained;
    result.outside_session_cgroup = sweep.outside_session_cgroup;
    return result;
  }

  std::string epic_private_session_cgroup_for_tests() {
    return epic_private_session_cgroup();
  }

  bool terminate_exact_generation_processes_for_tests(std::string_view session_instance_id, std::chrono::milliseconds graceful_timeout) {
    return terminate_isolated_session_processes(session_instance_id, "during exact-generation test"sv, nullptr, graceful_timeout);
  }

  bool exact_generation_transient_capture_failure_retries_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    const auto previous_pid = forced_missing_post_capture_identity_pid;
    const auto previous_remaining = forced_missing_post_capture_identity_failures_remaining;
    auto restore = util::fail_guard([previous_pid, previous_remaining]() {
      forced_missing_post_capture_identity_pid = previous_pid;
      forced_missing_post_capture_identity_failures_remaining = previous_remaining;
    });
    forced_missing_post_capture_identity_pid = forced_capture_failure_pid;
    forced_missing_post_capture_identity_failures_remaining = 1;
    return terminate_isolated_session_processes(session_instance_id, "during transient-capture test"sv);
  }

  bool exact_generation_persistent_capture_failure_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    const auto previous_pid = forced_missing_post_capture_identity_pid;
    const auto previous_remaining = forced_missing_post_capture_identity_failures_remaining;
    auto restore = util::fail_guard([previous_pid, previous_remaining]() {
      forced_missing_post_capture_identity_pid = previous_pid;
      forced_missing_post_capture_identity_failures_remaining = previous_remaining;
    });
    forced_missing_post_capture_identity_pid = forced_capture_failure_pid;
    forced_missing_post_capture_identity_failures_remaining = -1;
    return !terminate_isolated_session_processes(session_instance_id, "during persistent-capture test"sv);
  }

  bool exact_generation_missing_post_capture_identity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_missing_identity_pid
  ) {
    const auto previous_pid = forced_missing_post_capture_identity_pid;
    const auto previous_remaining = forced_missing_post_capture_identity_failures_remaining;
    auto restore = util::fail_guard([previous_pid, previous_remaining]() {
      forced_missing_post_capture_identity_pid = previous_pid;
      forced_missing_post_capture_identity_failures_remaining = previous_remaining;
    });
    forced_missing_post_capture_identity_pid = forced_missing_identity_pid;
    forced_missing_post_capture_identity_failures_remaining = -1;
    return !terminate_isolated_session_processes(
      session_instance_id,
      "during missing post-capture identity test"sv
    );
  }

  bool exact_generation_mixed_capture_failures_fail_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_transient_pid,
    pid_t forced_hard_pid,
    int &capture_attempts
  ) {
    const auto previous_missing_pid = forced_missing_post_capture_identity_pid;
    const auto previous_missing_remaining = forced_missing_post_capture_identity_failures_remaining;
    const auto previous_hard_pid = forced_isolated_session_capture_failure_pid;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([
      previous_missing_pid,
      previous_missing_remaining,
      previous_hard_pid,
      previous_attempt_counter
    ]() {
      forced_missing_post_capture_identity_pid = previous_missing_pid;
      forced_missing_post_capture_identity_failures_remaining = previous_missing_remaining;
      forced_isolated_session_capture_failure_pid = previous_hard_pid;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_missing_post_capture_identity_pid = forced_transient_pid;
    forced_missing_post_capture_identity_failures_remaining = -1;
    forced_isolated_session_capture_failure_pid = forced_hard_pid;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return !terminate_isolated_session_processes(session_instance_id, "during mixed-capture test"sv);
  }

  bool exact_generation_live_post_capture_ambiguity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  ) {
    const auto previous_pid = forced_live_post_capture_ambiguity_pid;
    const auto previous_hidden = forced_live_post_capture_token_hidden;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([previous_pid, previous_hidden, previous_attempt_counter]() {
      forced_live_post_capture_ambiguity_pid = previous_pid;
      forced_live_post_capture_token_hidden = previous_hidden;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_live_post_capture_ambiguity_pid = forced_ambiguous_pid;
    forced_live_post_capture_token_hidden = false;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return !terminate_isolated_session_processes(session_instance_id, "during live-ambiguity test"sv);
  }

  bool exact_generation_unreadable_candidate_cannot_disappear_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  ) {
    const auto previous_pid = forced_unreadable_environ_pid;
    const auto previous_remaining = forced_unreadable_environ_failures_remaining;
    const auto previous_hidden = forced_unreadable_environ_token_hidden;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([
      previous_pid,
      previous_remaining,
      previous_hidden,
      previous_attempt_counter
    ]() {
      forced_unreadable_environ_pid = previous_pid;
      forced_unreadable_environ_failures_remaining = previous_remaining;
      forced_unreadable_environ_token_hidden = previous_hidden;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_unreadable_environ_pid = forced_ambiguous_pid;
    forced_unreadable_environ_failures_remaining = 1;
    forced_unreadable_environ_token_hidden = false;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return !terminate_isolated_session_processes(
      session_instance_id,
      "during unreadable-candidate ambiguity test"sv
    );
  }

  bool exact_generation_missing_pre_capture_identity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  ) {
    const auto previous_pid = forced_pre_capture_identity_read_error_pid;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([previous_pid, previous_attempt_counter]() {
      forced_pre_capture_identity_read_error_pid = previous_pid;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_pre_capture_identity_read_error_pid = forced_ambiguous_pid;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return !terminate_isolated_session_processes(
      session_instance_id,
      "during missing pre-capture identity test"sv
    );
  }

  bool exact_generation_owned_candidate_survives_other_retry_for_tests(
    std::string_view session_instance_id,
    pid_t forced_owned_pid,
    pid_t forced_transient_pid,
    int &capture_attempts
  ) {
    const auto previous_owned_pid = forced_owned_token_hidden_after_capture_pid;
    const auto previous_owned_hidden = forced_owned_token_hidden_after_capture;
    const auto previous_missing_pid = forced_missing_post_capture_identity_pid;
    const auto previous_missing_remaining = forced_missing_post_capture_identity_failures_remaining;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([
      previous_owned_pid,
      previous_owned_hidden,
      previous_missing_pid,
      previous_missing_remaining,
      previous_attempt_counter
    ]() {
      forced_owned_token_hidden_after_capture_pid = previous_owned_pid;
      forced_owned_token_hidden_after_capture = previous_owned_hidden;
      forced_missing_post_capture_identity_pid = previous_missing_pid;
      forced_missing_post_capture_identity_failures_remaining = previous_missing_remaining;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_owned_token_hidden_after_capture_pid = forced_owned_pid;
    forced_owned_token_hidden_after_capture = false;
    forced_missing_post_capture_identity_pid = forced_transient_pid;
    forced_missing_post_capture_identity_failures_remaining = 1;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return terminate_isolated_session_processes(
      session_instance_id,
      "during owned-candidate retention test"sv
    );
  }

  bool exact_generation_pidfd_esrch_retries_for_tests(
    std::string_view session_instance_id,
    pid_t forced_esrch_pid,
    int &capture_attempts
  ) {
    const auto previous_pid = forced_pidfd_open_esrch_pid;
    const auto previous_remaining = forced_pidfd_open_esrch_failures_remaining;
    const auto previous_attempt_counter = exact_generation_capture_attempt_counter_for_tests;
    auto restore = util::fail_guard([previous_pid, previous_remaining, previous_attempt_counter]() {
      forced_pidfd_open_esrch_pid = previous_pid;
      forced_pidfd_open_esrch_failures_remaining = previous_remaining;
      exact_generation_capture_attempt_counter_for_tests = previous_attempt_counter;
    });
    capture_attempts = 0;
    forced_pidfd_open_esrch_pid = forced_esrch_pid;
    forced_pidfd_open_esrch_failures_remaining = 1;
    exact_generation_capture_attempt_counter_for_tests = &capture_attempts;
    return terminate_isolated_session_processes(session_instance_id, "during pidfd ESRCH test"sv);
  }

  bool exact_generation_proc_enumeration_error_fails_closed_for_tests(
    std::string_view session_instance_id
  ) {
    const auto previous = forced_proc_directory_enumeration_error;
    auto restore = util::fail_guard([previous]() {
      forced_proc_directory_enumeration_error = previous;
    });
    forced_proc_directory_enumeration_error = true;
    return !terminate_isolated_session_processes(session_instance_id, "during enumeration-error test"sv);
  }

  bool exact_generation_unknown_ancestry_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_unknown_pid
  ) {
    const auto previous = forced_proc_ancestry_unknown_pid;
    auto restore = util::fail_guard([previous]() {
      forced_proc_ancestry_unknown_pid = previous;
    });
    forced_proc_ancestry_unknown_pid = forced_unknown_pid;
    return !terminate_isolated_session_processes(session_instance_id, "during unknown-ancestry test"sv);
  }

  bool exact_generation_post_capture_enumeration_error_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t captured_pid
  ) {
    const auto previous_after_pid = forced_proc_directory_error_after_capture_pid;
    const auto previous_error = forced_proc_directory_enumeration_error;
    auto restore = util::fail_guard([previous_after_pid, previous_error]() {
      forced_proc_directory_error_after_capture_pid = previous_after_pid;
      forced_proc_directory_enumeration_error = previous_error;
    });
    forced_proc_directory_error_after_capture_pid = captured_pid;
    return !terminate_isolated_session_processes(
      session_instance_id,
      "during post-capture enumeration-error test"sv
    );
  }

  bool exact_generation_reused_pid_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t reused_pid
  ) {
    const auto previous = forced_reused_exact_generation_pid;
    auto restore = util::fail_guard([previous]() {
      forced_reused_exact_generation_pid = previous;
    });
    forced_reused_exact_generation_pid = reused_pid;
    return !terminate_isolated_session_processes(session_instance_id, "during reused-pid test"sv);
  }

  exact_generation_snapshot_test_result_t exact_generation_snapshot_for_tests(
    std::string_view session_instance_id,
    const std::set<pid_t> &recorded_flatpak_sandboxes
  ) {
    const auto previous = forced_flatpak_sandbox_pids_for_tests;
    auto restore = util::fail_guard([previous]() {
      forced_flatpak_sandbox_pids_for_tests = previous;
    });
    forced_flatpak_sandbox_pids_for_tests = &recorded_flatpak_sandboxes;
    const auto snapshot = isolated_session_process_snapshot_after_quiescence(session_instance_id, "during snapshot test"sv);
    exact_generation_snapshot_test_result_t result;
    result.capture_complete = snapshot.capture_complete;
    for (const auto &handle : snapshot.owned) {
      result.owned.push_back(handle.pid);
    }
    for (const auto &handle : snapshot.flatpak_sandboxes) {
      result.flatpak_sandboxes.push_back(handle.pid);
    }
    for (const auto &process : snapshot.unattributed) {
      result.unattributed.push_back(process.pid);
      result.reasons.push_back(process.reason);
    }
    return result;
  }

  bool exact_generation_pidfd_open_error_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_pid
  ) {
    const auto previous = forced_pidfd_open_failure_pid;
    auto restore = util::fail_guard([previous]() {
      forced_pidfd_open_failure_pid = previous;
    });
    forced_pidfd_open_failure_pid = forced_pid;
    return !terminate_isolated_session_processes(session_instance_id, "during pidfd-open-error test"sv);
  }

  bool proc_t::isolated_session_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    const auto previous_failure_pid = forced_isolated_session_capture_failure_pid;
    const auto previous_instance_id = _session_instance_id;
    const auto previous_used_cage = _session_used_cage_compositor;
    const auto previous_cleanup_complete = _exact_generation_cleanup_complete;
    forced_isolated_session_capture_failure_pid = forced_capture_failure_pid;
    _session_instance_id = session_instance_id;
    _session_used_cage_compositor = true;
    _exact_generation_cleanup_complete = true;
    auto restore_state = util::fail_guard([
      this,
      previous_failure_pid,
      previous_instance_id,
      previous_used_cage,
      previous_cleanup_complete
    ]() {
      forced_isolated_session_capture_failure_pid = previous_failure_pid;
      _session_instance_id = previous_instance_id;
      _session_used_cage_compositor = previous_used_cage;
      _exact_generation_cleanup_complete = previous_cleanup_complete;
    });

    terminate_isolated_session_generation();
    finish_isolated_session_generation_cleanup();
    return !_exact_generation_cleanup_complete &&
           _session_used_cage_compositor &&
           _session_instance_id == session_instance_id &&
           isolated_session_generation_blocks_launch(
             _session_used_cage_compositor,
             !_session_instance_id.empty()
           );
  }

  bool proc_t::non_cage_detached_generation_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t direct_child_pid
  ) {
    int pidfd_open_error = 0;
    auto tracked_child = open_process_pidfd(direct_child_pid, pidfd_open_error);
    if (!tracked_child) {
      return false;
    }
    const auto previous_app = _app;
    const auto previous_instance_id = _session_instance_id;
    const auto previous_used_cage = _session_used_cage_compositor;
    const auto previous_used_gamescope = _session_used_gamescope_runtime;
    const auto previous_cleanup_complete = _exact_generation_cleanup_complete;
    _app = {};
    _app.detached = {"detached-generation-test"};
    _session_instance_id = session_instance_id;
    _session_used_cage_compositor = false;
    _session_used_gamescope_runtime = false;
    _exact_generation_cleanup_complete = true;
    auto restore_state = util::fail_guard([
      this,
      previous_app,
      previous_instance_id,
      previous_used_cage,
      previous_used_gamescope,
      previous_cleanup_complete
    ]() {
      _app = previous_app;
      _session_instance_id = previous_instance_id;
      _session_used_cage_compositor = previous_used_cage;
      _session_used_gamescope_runtime = previous_used_gamescope;
      _exact_generation_cleanup_complete = previous_cleanup_complete;
    });

    _detached_child_pidfds.emplace_back(std::move(*tracked_child));
    terminate_isolated_session_generation();
    finish_isolated_session_generation_cleanup();
    return _exact_generation_cleanup_complete && _session_instance_id.empty();
  }

  bool proc_t::non_cage_detached_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    int pidfd_open_error = 0;
    auto tracked_child = open_process_pidfd(forced_capture_failure_pid, pidfd_open_error);
    if (!tracked_child) {
      return false;
    }
    const auto previous_failure_pid = forced_isolated_session_capture_failure_pid;
    const auto previous_app = _app;
    const auto previous_instance_id = _session_instance_id;
    const auto previous_used_cage = _session_used_cage_compositor;
    const auto previous_used_gamescope = _session_used_gamescope_runtime;
    const auto previous_cleanup_complete = _exact_generation_cleanup_complete;
    forced_isolated_session_capture_failure_pid = forced_capture_failure_pid;
    _app = {};
    _app.detached = {"detached-generation-test"};
    _session_instance_id = session_instance_id;
    _session_used_cage_compositor = false;
    _session_used_gamescope_runtime = false;
    _exact_generation_cleanup_complete = true;
    auto restore_state = util::fail_guard([
      this,
      previous_failure_pid,
      previous_app,
      previous_instance_id,
      previous_used_cage,
      previous_used_gamescope,
      previous_cleanup_complete
    ]() {
      forced_isolated_session_capture_failure_pid = previous_failure_pid;
      _app = previous_app;
      _session_instance_id = previous_instance_id;
      _session_used_cage_compositor = previous_used_cage;
      _session_used_gamescope_runtime = previous_used_gamescope;
      _exact_generation_cleanup_complete = previous_cleanup_complete;
    });

    _detached_child_pidfds.emplace_back(std::move(*tracked_child));
    terminate_isolated_session_generation();
    finish_isolated_session_generation_cleanup();
    const bool retained_after_capture_failure =
      !_exact_generation_cleanup_complete &&
      !_session_used_cage_compositor &&
      _session_instance_id == session_instance_id &&
      isolated_session_generation_blocks_launch(
        _session_used_cage_compositor,
        !_session_instance_id.empty()
      );

    // execute_impl() calls terminate_impl() once more before it reaches the
    // retained-generation relaunch gate. By then the stopped app metadata has
    // already been cleared, so the retained credential must remain authoritative
    // without consulting _app again.
    _app = {};
    finish_isolated_session_generation_cleanup();
    return retained_after_capture_failure &&
           _session_instance_id == session_instance_id &&
           isolated_session_generation_blocks_launch(
             _session_used_cage_compositor,
             !_session_instance_id.empty()
           );
  }

  bool proc_t::non_cage_detached_partial_launch_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t prior_child_pid
  ) {
    int pidfd_open_error = 0;
    auto tracked_child = open_process_pidfd(prior_child_pid, pidfd_open_error);
    if (!tracked_child) {
      return false;
    }
    const auto previous_app = _app;
    const auto previous_instance_id = _session_instance_id;
    const auto previous_used_cage = _session_used_cage_compositor;
    const auto previous_used_gamescope = _session_used_gamescope_runtime;
    const auto previous_authority_complete = _detached_child_authority_complete;
    const auto previous_cleanup_complete = _exact_generation_cleanup_complete;
    _app = {};
    _app.detached = {"detached-generation-test-1", "detached-generation-test-2"};
    _session_instance_id = session_instance_id;
    _session_used_cage_compositor = false;
    _session_used_gamescope_runtime = false;
    _detached_child_authority_complete = true;
    _exact_generation_cleanup_complete = true;
    auto restore_state = util::fail_guard([
      this,
      previous_app,
      previous_instance_id,
      previous_used_cage,
      previous_used_gamescope,
      previous_authority_complete,
      previous_cleanup_complete
    ]() {
      _app = previous_app;
      _session_instance_id = previous_instance_id;
      _session_used_cage_compositor = previous_used_cage;
      _session_used_gamescope_runtime = previous_used_gamescope;
      _detached_child_authority_complete = previous_authority_complete;
      _exact_generation_cleanup_complete = previous_cleanup_complete;
    });

    _detached_child_pidfds.emplace_back(std::move(*tracked_child));
    const bool direct_cleanup_complete = cleanup_tracked_detached_children_after_launch_failure();
    terminate_isolated_session_generation();
    finish_isolated_session_generation_cleanup();
    return direct_cleanup_complete &&
           _detached_child_pidfds.empty() &&
           _exact_generation_cleanup_complete &&
           _session_instance_id.empty();
  }

  bool proc_t::terminate_session_owned_steam_before_cage_stop_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id
  ) {
    const auto previous_app = _app;
    const auto previous_used_cage = _session_used_cage_compositor;
    const auto previous_instance_id = _session_instance_id;
    const auto previous_descendants_only = forced_steam_ownership_descendants_only;
    const auto previous_test_pids = forced_steam_ownership_test_pids;
    _app = app;
    _session_used_cage_compositor = session_owned_cage;
    _session_instance_id = session_instance_id;
    forced_steam_ownership_descendants_only = true;
    forced_steam_ownership_test_pids.clear();
    auto restore_state = util::fail_guard([
      this,
      previous_app,
      previous_used_cage,
      previous_instance_id,
      previous_descendants_only,
      previous_test_pids
    ]() {
      _app = previous_app;
      _session_used_cage_compositor = previous_used_cage;
      _session_instance_id = previous_instance_id;
      forced_steam_ownership_descendants_only = previous_descendants_only;
      forced_steam_ownership_test_pids = previous_test_pids;
    });
    return terminate_session_owned_steam_before_cage_stop_impl(
      _app,
      _session_used_cage_compositor,
      _session_instance_id,
      boost::this_process::environment(),
      {},
      {}
    );
  }

  bool isolated_session_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    boost::process::v1::environment env = boost::this_process::environment();
    proc_t test_process {std::move(env), {}};
    return test_process.isolated_session_capture_failure_retains_generation_for_tests(
      session_instance_id,
      forced_capture_failure_pid
    );
  }

  bool non_cage_detached_generation_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t direct_child_pid
  ) {
    boost::process::v1::environment env = boost::this_process::environment();
    proc_t test_process {std::move(env), {}};
    return test_process.non_cage_detached_generation_cleanup_for_tests(
      session_instance_id,
      direct_child_pid
    );
  }

  bool non_cage_detached_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  ) {
    boost::process::v1::environment env = boost::this_process::environment();
    proc_t test_process {std::move(env), {}};
    return test_process.non_cage_detached_capture_failure_retains_generation_for_tests(
      session_instance_id,
      forced_capture_failure_pid
    );
  }

  bool non_cage_detached_partial_launch_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t prior_child_pid
  ) {
    boost::process::v1::environment env = boost::this_process::environment();
    proc_t test_process {std::move(env), {}};
    return test_process.non_cage_detached_partial_launch_cleanup_for_tests(
      session_instance_id,
      prior_child_pid
    );
  }

  bool terminate_session_owned_steam_before_cage_stop_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id
  ) {
    boost::process::v1::environment env = boost::this_process::environment();
    proc_t test_process {std::move(env), {}};
    return test_process.terminate_session_owned_steam_before_cage_stop_for_tests(
      app,
      session_owned_cage,
      session_instance_id
    );
  }

  bool terminate_session_owned_steam_with_forced_capture_failure_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t forced_pid
  ) {
    const auto previous = forced_steam_ownership_capture_failure_pid;
    auto restore = util::fail_guard([previous]() {
      forced_steam_ownership_capture_failure_pid = previous;
    });
    forced_steam_ownership_capture_failure_pid = forced_pid;
    return terminate_session_owned_steam_before_cage_stop_for_tests(
      app,
      session_owned_cage,
      session_instance_id
    );
  }

  bool terminate_session_owned_steam_with_pidfd_open_error_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t forced_pid
  ) {
    const auto previous = forced_pidfd_open_failure_pid;
    auto restore = util::fail_guard([previous]() {
      forced_pidfd_open_failure_pid = previous;
    });
    forced_pidfd_open_failure_pid = forced_pid;
    return terminate_session_owned_steam_before_cage_stop_for_tests(
      app,
      session_owned_cage,
      session_instance_id
    );
  }

  bool terminate_session_owned_steam_with_post_capture_enumeration_error_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t captured_pid
  ) {
    const auto previous_after_pid = forced_proc_directory_error_after_capture_pid;
    const auto previous_error = forced_proc_directory_enumeration_error;
    auto restore = util::fail_guard([previous_after_pid, previous_error]() {
      forced_proc_directory_error_after_capture_pid = previous_after_pid;
      forced_proc_directory_enumeration_error = previous_error;
    });
    forced_proc_directory_error_after_capture_pid = captured_pid;
    return terminate_session_owned_steam_before_cage_stop_for_tests(
      app,
      session_owned_cage,
      session_instance_id
    );
  }

  bool terminate_session_owned_steam_with_reused_pid_for_tests(
    const ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t reused_pid
  ) {
    const auto previous = forced_reused_exact_generation_pid;
    auto restore = util::fail_guard([previous]() {
      forced_reused_exact_generation_pid = previous;
    });
    forced_reused_exact_generation_pid = reused_pid;
    return terminate_session_owned_steam_before_cage_stop_for_tests(
      app,
      session_owned_cage,
      session_instance_id
    );
  }

  bool isolated_session_generation_blocks_launch_for_tests(
    bool session_owned_cage,
    bool generation_available
  ) {
    return isolated_session_generation_blocks_launch(session_owned_cage, generation_available);
  }

  bool isolated_session_requires_exact_generation_cleanup_for_tests(
    bool session_owned_cage,
    bool has_detached_commands,
    bool has_main_command
  ) {
    return isolated_session_requires_exact_generation_cleanup(
      session_owned_cage,
      has_detached_commands,
      has_main_command
    );
  }

  bool unreadable_environ_latches_capture_for_tests(
    int read_error,
    std::optional<uid_t> real_uid,
    uid_t own_uid,
    std::optional<bool> descends_from_polaris
  ) {
    return unreadable_environ_latches_capture(read_error, real_uid, own_uid, descends_from_polaris);
  }

  bool unreadable_environ_capture_failure_may_retry_for_tests(
    int read_error,
    std::optional<uid_t> real_uid,
    uid_t own_uid,
    std::optional<bool> descends_from_polaris
  ) {
    return unreadable_environ_capture_failure_may_retry(
      read_error,
      real_uid,
      own_uid,
      descends_from_polaris
    );
  }

  bool isolated_session_cleanup_resets_router_for_tests(
    bool session_owned_cage,
    bool generation_available,
    bool exact_cleanup_complete
  ) {
    return isolated_session_cleanup_resets_router(
      session_owned_cage,
      generation_available,
      exact_cleanup_complete
    );
  }

  bool isolated_session_stops_compositor_before_sweep_for_tests(bool session_owned_cage, bool gamescope_runtime) {
    return isolated_session_stops_compositor_before_sweep(session_owned_cage, gamescope_runtime);
  }

  std::chrono::milliseconds isolated_session_sweep_grace_for_tests(
    bool compositor_stopped_first,
    bool apps_stopped_first,
    std::chrono::seconds exit_timeout
  ) {
    return isolated_session_sweep_grace(compositor_stopped_first, apps_stopped_first, exit_timeout);
  }

  bool isolated_session_cleanup_clears_state_for_tests(
    bool session_owned_cage,
    bool generation_available,
    bool exact_cleanup_complete
  ) {
    return isolated_session_cleanup_clears_state(
      session_owned_cage,
      generation_available,
      exact_cleanup_complete
    );
  }

  bool isolated_session_uses_legacy_group_termination_for_tests(
    bool session_owned_cage,
    bool immediate
  ) {
    return isolated_session_uses_legacy_group_termination(session_owned_cage, immediate);
  }

  bool isolated_session_detaches_legacy_handles_for_tests(bool session_owned_cage) {
    return isolated_session_detaches_legacy_handles(session_owned_cage);
  }

#endif

#ifdef _WIN32
  VDISPLAY::DRIVER_STATUS vDisplayDriverStatus = VDISPLAY::DRIVER_STATUS::UNKNOWN;

  void onVDisplayWatchdogFailed() {
    vDisplayDriverStatus = VDISPLAY::DRIVER_STATUS::WATCHDOG_FAILED;
    VDISPLAY::closeVDisplayDevice();
  }

  void initVDisplayDriver() {
    vDisplayDriverStatus = VDISPLAY::openVDisplayDevice();
    if (vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
      if (!VDISPLAY::startPingThread(onVDisplayWatchdogFailed)) {
        onVDisplayWatchdogFailed();
        return;
      }
    }
  }
#endif

#ifdef __linux__
  // Linux virtual display state — holds the active virtual display instance, if any
  static std::optional<virtual_display::vdisplay_t> linux_vdisplay;
#ifdef POLARIS_TESTS
  // Observe only platform display effects; the real stop authority, pidfd sweep,
  // context retirement and result publication still run unchanged in the fixture.
  struct host_virtual_shutdown_observer_t {
    int destroy_calls = 0;
    int revert_calls = 0;
    int reset_calls = 0;
    int fail_destroy_remaining = 0;
    pid_t child_pid = -1;
    bool child_reaped_before_destroy = false;
  };
  static thread_local host_virtual_shutdown_observer_t *host_virtual_shutdown_observer = nullptr;
#endif
  // Exact Hyprland layout authority for Desktop Takeover. It must be restored
  // before the virtual output may be destroyed.
  static std::optional<desktop_takeover::state_t> linux_desktop_takeover;

  /**
   * @brief Check whether Linux virtual display support is currently available.
   *
   * virtual_display::detect_backend() already owns a short-lived probe cache.
   * Do not add a process-lifetime cache here: app discovery runs before
   * platf::init(), and a transient early false result must be recoverable.
   */
  bool isLinuxVDisplayAvailable() {
    return virtual_display::is_available();
  }

  namespace linux_display {
    // Thin wrappers — topology lives in display_topology for path plugins.
    void enable_streaming_display(int width, int height, int refresh_hz) {
      display_topology::prepare_for_stream(width, height, refresh_hz);
    }

    void disable_streaming_display() {
      display_topology::restore_after_stream();
    }
  }  // namespace linux_display
#endif

  class deinit_t: public platf::deinit_t {
  public:
    ~deinit_t() {
      proc.terminate();
    }
  };

  std::unique_ptr<platf::deinit_t> init() {
#ifdef __linux__
    if (desktop_takeover::cleanup_stale()) {
      virtual_display::cleanup_stale();
    } else {
      BOOST_LOG(error) << "Skipping stale virtual-display cleanup because Desktop Takeover restoration is still pending"sv;
    }
#endif
    return std::make_unique<deinit_t>();
  }

  /**
   * @brief Wait for a configured command to exit within a caller-selected bound.
   *
   * Prep commands in execute_impl and undo commands in terminate_impl run
   * synchronously on the thread that holds the session lifecycle lock, so an
   * unbounded wait on either freezes launch, resume, stop, and every status
   * query behind it until the host is killed. Long-running work belongs in an
   * app's detached commands.
   *
   * The resume and pause state commands deliberately do not use this: they run
   * on a detached thread holding no lock, where taking a long time is fine.
   *
   * A configured 0 means "kill the process group at once" for the app itself.
   * When it reaches this helper, it falls back to the 5s configured-command
   * default rather than killing the command instantly. Infrastructure callers
   * may provide their own timeout instead of inheriting the app's exit policy.
   *
   * child::wait_for() is deprecated as unreliable, so this polls the same way
   * terminate_process_group() below does.
   */
  bool wait_for_configured_command(
    boost::process::v1::child &child,
    std::string_view command,
    std::chrono::seconds command_timeout
  ) {
    const auto timeout = command_timeout.count() > 0 ? command_timeout : std::chrono::seconds {5};

    auto remaining = timeout;
    while (child.running() && (--remaining).count() >= 0) {
      std::this_thread::sleep_for(1s);
    }

    const bool timed_out = child.running();
    if (timed_out) {
      BOOST_LOG(warning) << "Command ["sv << command << "] did not exit within "sv
                         << timeout.count() << "s; terminating it"sv;
      std::error_code terminate_ec;
      child.terminate(terminate_ec);
      if (terminate_ec) {
        BOOST_LOG(warning) << "Couldn't terminate ["sv << command << "]: "sv << terminate_ec.message();
      }
    }

    // Reaps whether it exited on its own or was just killed.
    child.wait();
    return timed_out;
  }

  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout) {
    if (group.valid() && platf::process_group_running((std::uintptr_t) group.native_handle())) {
      if (exit_timeout.count() > 0) {
        // Request processes in the group to exit gracefully
        if (platf::request_process_group_exit((std::uintptr_t) group.native_handle())) {
          // If the request was successful, wait for a little while for them to exit.
          BOOST_LOG(info) << "Successfully requested the app to exit. Waiting up to "sv << exit_timeout.count() << " seconds for it to close."sv;

          // group::wait_for() and similar functions are broken and deprecated, so we use a simple polling loop
          while (platf::process_group_running((std::uintptr_t) group.native_handle()) && (--exit_timeout).count() >= 0) {
            std::this_thread::sleep_for(1s);
          }

          if (exit_timeout.count() < 0) {
            BOOST_LOG(warning) << "App did not fully exit within the timeout. Terminating the app's remaining processes."sv;
          } else {
            BOOST_LOG(info) << "All app processes have successfully exited."sv;
          }
        } else {
          BOOST_LOG(info) << "App did not respond to a graceful termination request. Forcefully terminating the app's processes."sv;
        }
      } else {
        BOOST_LOG(info) << "No graceful exit timeout was specified for this app. Forcefully terminating the app's processes."sv;
      }

      // We always call terminate() even if we waited successfully for all processes above.
      // This ensures the process group state is consistent with the OS in boost.
      std::error_code ec;
      group.terminate(ec);
      group.detach();
    }

    if (proc.valid()) {
      // avoid zombie process
      proc.detach();
    }
  }

  boost::filesystem::path find_working_directory(const std::string &cmd, const boost::process::v1::environment &env) {
    // Parse the raw command string into parts to get the actual command portion
#ifdef _WIN32
    auto parts = boost::program_options::split_winmain(cmd);
#else
    auto parts = boost::program_options::split_unix(cmd);
#endif
    if (parts.empty()) {
      BOOST_LOG(error) << "Unable to parse command: "sv << cmd;
      return boost::filesystem::path();
    }

    BOOST_LOG(debug) << "Parsed target ["sv << parts.at(0) << "] from command ["sv << cmd << ']';

    // If the target is a URL, don't parse any further here
    if (parts.at(0).find("://") != std::string::npos) {
      return boost::filesystem::path();
    }

    // If the cmd path is not an absolute path, resolve it using our PATH variable
    boost::filesystem::path cmd_path(parts.at(0));
    if (!cmd_path.is_absolute()) {
      cmd_path = boost::process::v1::search_path(parts.at(0));
      if (cmd_path.empty()) {
        BOOST_LOG(error) << "Unable to find executable ["sv << parts.at(0) << "]. Is it in your PATH?"sv;
        return boost::filesystem::path();
      }
    }

    BOOST_LOG(debug) << "Resolved target ["sv << parts.at(0) << "] to path ["sv << cmd_path << ']';

    // Now that we have a complete path, we can just use parent_path()
    return cmd_path.parent_path();
  }

  std::string early_exit_reason(int wait_status, std::chrono::milliseconds after_launch) {
    const auto when = std::format("{:.1f} s after it started", after_launch.count() / 1000.0);
#ifndef _WIN32
    if (WIFSIGNALED(wait_status)) {
      return "the app's program was ended " + when + ", by signal " + std::to_string(WTERMSIG(wait_status));
    }
    const int code = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : wait_status;
#else
    const int code = wait_status;
#endif
    auto reason = "the app's program exited " + when + ", with code " + std::to_string(code);
    if (code == 127) {
      reason += ", which usually means the command it runs was not found";
    } else if (code == 126) {
      reason += ", which usually means the command it runs could not be run";
    }
    return reason;
  }

  std::optional<missing_launch_path_t> missing_launch_path(
    const std::string &cmd,
    const std::string &working_dir,
    const std::function<bool(const std::string &)> &exists
  ) {
    std::vector<std::string> words;
    try {
#ifdef _WIN32
      words = boost::program_options::split_winmain(cmd);
#else
      words = boost::program_options::split_unix(cmd);
#endif
    } catch (const std::exception &) {
      words.clear();
    }
    auto program = words.begin();
    if (program != words.end() && std::filesystem::path(*program).filename() == "env") {
      const auto assignment = [](const std::string &word) {
        const auto equals = word.find('=');
        return equals != std::string::npos && equals > 0 && word.find('/') > equals && !word.starts_with('-');
      };
      program = std::find_if_not(std::next(program), words.end(), assignment);
      if (program != words.end() && program->starts_with('-')) {
        program = words.end();
      }
    }
    if (program != words.end() && std::filesystem::path(*program).is_absolute() && !exists(*program)) {
      return missing_launch_path_t {false, *program};
    }
    if (!working_dir.empty() && !exists(working_dir)) {
      return missing_launch_path_t {true, working_dir};
    }
    return std::nullopt;
  }

  void proc_t::launch_input_only(std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    auto capture_owner = std::make_shared<const char>();
    _session_lifecycle_gate->begin_launch([&]() {
      session_lifecycle_sync().capture_owner.store(capture_owner);
    });
    auto release_launch = util::fail_guard([this]() {
      finish_session_launch();
    });
    launch_input_only_impl(std::move(launch_session));
  }

  bool proc_t::launch_input_only_and_raise(std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    launch_input_only_impl(launch_session);
    if (!rtsp_stream::launch_session_raise(std::move(launch_session))) {
      return false;
    }
    stream::session::cancel_disconnect_resume_timeout();
    return true;
  }

  void proc_t::launch_input_only_impl(std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    ++_session_generation;
    _app_id = input_only_app_id;
    _app_name = "Remote Input";
    _app.uuid = REMOTE_INPUT_UUID;
    _app.terminate_on_pause = true;
    allow_client_commands = false;
    placebo = true;
    _launch_session = std::move(launch_session);
    sync.metadata_capture_owner = sync.capture_owner.load();
    _client_session_report_recorded = false;
    _client_session_report_recorded_at = {};
    _client_session_report_recorded_unique_id.clear();
    if (_launch_session && _launch_session->session_token.empty()) {
      _launch_session->session_token = generate_session_token();
    }

#if defined POLARIS_TRAY && POLARIS_TRAY >= 1
    system_tray::update_tray_playing(_app_name);
#endif
  }

#ifdef __linux__
  bool resolved_reconnect_cadence_allowed(
      bool launch_owns_refresh_rate,
      int requested_fps,
      int active_fps,
      bool exact_private_refresh_reapply_will_run) {
    return !launch_owns_refresh_rate ||
           requested_fps == active_fps ||
           exact_private_refresh_reapply_will_run;
  }
#endif

  namespace {
    int validate_resolved_launch_profile_for_app(
        const ctx_t &app,
        const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session,
        const std::optional<client_profiles::client_profile_t> &client_profile) {
      if (!launch_session) return 400;
      const std::string selected_output_name =
        client_profile && !client_profile->output_name.empty() ?
          client_profile->output_name : config::video.output_name;
      bool launch_owns_refresh_rate = false;
#ifdef __linux__
      const auto resolved_selection = resolve_launch_selection_for_app(
        app, launch_selection_request_from_session(*launch_session));
      if (resolved_selection.refusal) return resolved_selection.refusal;
      auto effective_selection = resolved_selection.selection;
      if (effective_selection.empty()) {
        effective_selection = stream_display_policy::configured_selection();
      }
      launch_owns_refresh_rate =
        stream_display_policy::selection_owns_launch_refresh_rate(effective_selection);
#else
      bool virtual_display_supported = false;
      bool host_requires_virtual_display = false;
#if defined(_WIN32)
      virtual_display_supported =
        vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK ||
        vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::UNKNOWN;
      host_requires_virtual_display =
        config::video.linux_display.headless_mode ||
        !video::allow_encoder_probing();
#endif
      const std::string requested_topology = launch_session->virtual_display ?
        "host_virtual_display" :
        launch_session->user_locked_virtual_display ? "desktop_display" : "";
      const auto topology = launch_profile::resolve_non_linux_topology(
        requested_topology,
        launch_session->user_locked_virtual_display,
        false,
        !launch_session->user_locked_virtual_display && app.virtual_display,
        virtual_display_supported,
        host_requires_virtual_display
      );
      launch_owns_refresh_rate = topology.launch_owns_refresh_rate;
#endif
      launch_session->host_max_fps.reset();
      if (launch_owns_refresh_rate) {
        // Same ceiling the Optimize API resolved and /serverinfo advertised
        // (#686); a launch must not be clamped below what it was promised.
        launch_session->host_max_fps = launch_profile::owned_display_refresh_ceiling_hz() * 1000;
      } else if (const auto refresh_rate =
                   display_device::active_refresh_rate_hz_hint(selected_output_name)) {
        launch_session->host_max_fps = *refresh_rate * 1000;
      }

      const auto current_codec_support = video::advertised_codec_capability_state();
      launch_session->host_hdr_capable =
        current_codec_support.hevc_mode >= 3 || current_codec_support.av1_mode >= 3;

      if (!launch_session->resolved_profile_from_client) return 0;
      if (launch_session->host_max_fps &&
          launch_session->requested_fps > *launch_session->host_max_fps) {
        BOOST_LOG(warning) << "process: rejecting exact resolved profile above final output refresh cap: "sv
                           << launch_session->requested_fps << " > " << *launch_session->host_max_fps;
        return 409;
      }
      if (config::video.max_bitrate > 0 &&
          launch_session->explicit_target_bitrate_kbps &&
          *launch_session->explicit_target_bitrate_kbps > config::video.max_bitrate) {
        BOOST_LOG(warning) << "process: rejecting exact resolved profile above configured bitrate cap: "sv
                           << *launch_session->explicit_target_bitrate_kbps
                           << " > " << config::video.max_bitrate;
        return 409;
      }
      const bool encoder_capability_is_final =
        !launch_session->encoder_backend_explicit ||
        !launch_session->effective_encoder_backend.empty();
      if (encoder_capability_is_final &&
          launch_session->enable_hdr && launch_session->host_hdr_capable == false) {
        BOOST_LOG(warning) << "process: rejecting exact resolved HDR profile because the final encoder lacks HDR support"sv;
        return 409;
      }
      return 0;
    }
  }

  void proc_t::bind_prelaunch_transition(std::uint64_t transition_generation) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _prelaunch_transition_generation = transition_generation;
  }

  int proc_t::execute_admitted(const ctx_t& app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    const bool no_active_sessions_at_launch = rtsp_stream::session_count() == 0;
    return execute_impl(app, std::move(launch_session), no_active_sessions_at_launch);
  }

  int proc_t::execute(const ctx_t& app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    auto capture_owner = std::make_shared<const char>();
    _session_lifecycle_gate->begin_launch([&]() {
      session_lifecycle_sync().capture_owner.store(capture_owner);
    });
    auto release_launch = util::fail_guard([this]() {
      finish_session_launch();
    });
    const bool no_active_sessions_at_launch = rtsp_stream::session_count() == 0;
    return execute_impl(app, std::move(launch_session), no_active_sessions_at_launch);
  }

  namespace {
    /// Marks a stop as someone ending the session on purpose, for as long as the stop runs.
    struct session_end_request_scope_t {
      explicit session_end_request_scope_t(std::atomic<bool> &flag):
          flag {flag} {
        flag.store(true);
      }

      session_end_request_scope_t(const session_end_request_scope_t &) = delete;
      session_end_request_scope_t &operator=(const session_end_request_scope_t &) = delete;

      ~session_end_request_scope_t() {
        flag.store(false);
      }

      std::atomic<bool> &flag;
    };
  }  // namespace

  int proc_t::execute_and_raise(
    const ctx_t& app,
    std::shared_ptr<rtsp_stream::launch_session_t> launch_session,
    const std::function<int()> &publish
  ) {
    const bool no_active_sessions_at_launch = rtsp_stream::session_count() == 0;
    const auto err = execute_impl(app, launch_session, no_active_sessions_at_launch);
    if (!err) {
      // execute_impl has released the process metadata mutex. Keep lifecycle
      // admission while waiting for user interaction, and reauthorize publication.
      const auto prepare_error = prepare_capture_for_admitted_launch(launch_session);
      const auto publish_error = prepare_error ? prepare_error : publish();
      if (publish_error) {
        launch_session->cancel();
        // The launch never reached the client, so what it opened goes with it,
        // a title it opened in Game Mode included.
        const session_end_request_scope_t ending {session_lifecycle_sync().stop_ends_session};
        terminate_impl(false, true);
        return publish_error;
      }
      return 0;
    }
    return err;
  }

  int proc_t::validate_resolved_profile_for_running_app(
      const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session,
      bool exact_private_refresh_reapply_will_run) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
#ifdef __linux__
    if (_host_virtual_cleanup_pending) {
      return launch_failure::refuse(503, "previous_session_cleanup_pending", "The previous Host Virtual Display session is still stopping.", "End the session again after its processes can be verified; do not start another stream until cleanup finishes.");
    }
#endif
    if (_app_id == 0 || _app.uuid.empty() || !_launch_session || !launch_session) return launch_failure::refuse(503, "no_active_session", "There is no running app on the host to validate this resume against.", "Start the app again from the library.");
    if (launch_session->watch_only) {
      // A viewer attaches to the already-running capture generation. Pin its
      // topology semantics to the owner before validating capabilities so a
      // default viewer request cannot either replace or falsely conflict with
      // an explicit mirror/private owner launch.
      launch_session->stream_mode = _launch_session->stream_mode;
      launch_session->client_named_selection = _launch_session->client_named_selection;
      launch_session->client_selected_topology = _launch_session->client_selected_topology;
      launch_session->mirror_desktop = _launch_session->mirror_desktop;
      launch_session->virtual_display = _launch_session->virtual_display;
      launch_session->user_locked_virtual_display =
        _launch_session->user_locked_virtual_display;
      launch_session->force_private_after_desktop_steam_shutdown =
        _launch_session->force_private_after_desktop_steam_shutdown;
      launch_session->encoder_backend = _launch_session->encoder_backend;
      launch_session->encoder_backend_explicit = _launch_session->encoder_backend_explicit;
      launch_session->effective_encoder_backend = _launch_session->effective_encoder_backend;
    }
#ifdef __linux__
    if (const auto refusal = refuse_app_launch_as_before_launch(
        _app, launch_selection_request_from_session(*launch_session))) return refusal;
    // Resume receives a fresh request. Apply the same app display semantics as
    // execute_impl before comparing it with the normalized active launch.
    if (!launch_session->watch_only) apply_app_display_semantics(_app, *launch_session);
#endif
    if (launch_session->encoder_backend_explicit &&
        (!_launch_session->encoder_backend_explicit ||
         launch_session->encoder_backend != _launch_session->encoder_backend)) {
      BOOST_LOG(warning) << "process: rejecting reconnect encoder selection because the active app generation owns a different selection"sv;
      return 409;
    }
    const auto live_active_encoder = video::active_encoder_name();
    const auto active_effective_encoder = !live_active_encoder.empty() ?
      live_active_encoder : _launch_session->effective_encoder_backend;
    if (launch_session->encoder_backend_explicit &&
        launch_session->encoder_backend != "auto" &&
        active_effective_encoder != launch_session->encoder_backend) {
      BOOST_LOG(warning) << "process: rejecting reconnect because the active encoder does not satisfy the exact selection"sv;
      return 409;
    }
    launch_session->effective_encoder_backend = active_effective_encoder;
    if (!active_effective_encoder.empty()) {
      _launch_session->effective_encoder_backend = active_effective_encoder;
    }
    if (launch_session->resolved_profile_from_client) {
      if (!launch_session->expected_encoder_backend.empty() &&
          (!launch_session->encoder_backend_explicit ||
           launch_session->expected_encoder_backend != launch_session->encoder_backend ||
           !_launch_session->encoder_backend_explicit ||
           _launch_session->encoder_backend != launch_session->expected_encoder_backend)) {
        BOOST_LOG(warning) << "process: rejecting resolved resume profile whose expected encoder does not match the active app generation"sv;
        return 409;
      }
#ifdef __linux__
      const auto effective_topology = [this](
          const std::shared_ptr<rtsp_stream::launch_session_t> &session, bool watch_only) {
        auto request = launch_selection_request_from_session(*session);
        request.watch_only = watch_only;
        auto result = resolve_launch_selection_for_app(_app, request);
        if (result.selection.empty() && !result.refusal) result.selection = stream_display_policy::configured_selection();
        return result;
      };
      const auto requested_result = effective_topology(launch_session, launch_session->watch_only);
      if (requested_result.refusal) return requested_result.refusal;
      const auto active_result = _launch_session->expected_stream_mode.empty() ?
        effective_topology(_launch_session, launch_session->watch_only) :
        launch_selection_t {_launch_session->expected_stream_mode, false, 0};
      if (active_result.refusal) return active_result.refusal;
      const auto &requested_topology = requested_result.selection;
      const auto &active_topology = active_result.selection;
      if (!launch_session->watch_only &&
          game_mode_replaced_paused_topology(platf::game_mode_host::session_live(), requested_topology, active_topology)) {
        BOOST_LOG(info) << "process: refusing to resume a stream that paused as ["sv << active_topology
                        << "] because the host has gone into Steam Game Mode since"sv;
        return launch_failure::refuse(409, "game_mode_started_since_pause",
          "The host went into Steam Game Mode after this stream paused, so it cannot come back as it was.",
          "End the session, then start the game again. It streams the Game Mode screen.");
      }
      if (launch_session->expected_stream_mode.empty() ||
          requested_topology != launch_session->expected_stream_mode ||
          active_topology != launch_session->expected_stream_mode) {
        BOOST_LOG(warning) << "process: rejecting resolved resume profile whose expected topology does not match the active app generation"sv;
        return 409;
      }
      const bool active_labwc_refresh_reapply_will_run =
        exact_private_refresh_reapply_will_run &&
        _session_used_cage_compositor &&
        !_session_used_gamescope_runtime &&
        (active_topology == stream_display_policy::k_headless_stream ||
         active_topology == stream_display_policy::k_windowed_stream);
      if (!launch_session->watch_only &&
          !resolved_reconnect_cadence_allowed(
            stream_display_policy::selection_owns_launch_refresh_rate(active_topology),
            launch_session->requested_fps,
            _launch_session->fps,
            active_labwc_refresh_reapply_will_run
          )) {
        BOOST_LOG(warning) << "process: rejecting exact reconnect cadence change because the active launch-owned output cannot apply and verify it"sv;
        return 409;
      }
#else
      if (launch_session->virtual_display != _launch_session->virtual_display) {
        BOOST_LOG(warning) << "process: rejecting resolved resume profile for a display topology other than the active app generation"sv;
        return 409;
      }
#endif
      if (launch_session->mirror_desktop != _launch_session->mirror_desktop ||
          launch_session->force_private_after_desktop_steam_shutdown !=
            _launch_session->force_private_after_desktop_steam_shutdown) {
        BOOST_LOG(warning) << "process: rejecting resolved resume profile for launch semantics other than the active app generation"sv;
        return 409;
      }
    }
    const auto client_profile = client_profiles::get_client_profile(launch_session->device_name);
    return validate_resolved_launch_profile_for_app(_app, launch_session, client_profile);
  }

  int proc_t::prepare_capture_for_admitted_launch(
      const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session) {
    if (_session_lifecycle_gate->stop_in_progress()) {
      return launch_failure::refuse(503, "session_stopping", "The previous session is still stopping on the host.", "Wait a few seconds and launch again.");
    }
    // Resume keeps the authoritative app/owner record and admits a new capture
    // attempt. Bind that record before exposing an interactive cancellation.
    auto &sync = session_lifecycle_sync();
    std::shared_ptr<rtsp_stream::launch_session_t> authoritative_launch;
    std::shared_ptr<const char> capture_owner;
    video::config_t capture_config {};
    {
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      authoritative_launch = _launch_session;
      if (!authoritative_launch) {
        return launch_failure::refuse(503, "session_state_changed", "The session changed on the host while this launch was being admitted.", "Launch again.");
      }
#ifdef __linux__
      // A resume/viewer joins the admitted app's effective input route, even
      // when its request has different defaults or capture is already active.
      launch_session->input_capabilities = authoritative_launch->input_capabilities;
      // A host-default desktop stream can have no mirror request bit. execute_impl
      // froze the actual selection on the owning generation, also for legacy clients.
      launch_session->input_capabilities.mirror_desktop_keyboard =
        authoritative_launch->expected_stream_mode == stream_display_policy::k_desktop_display;
      if (launch_session != authoritative_launch) {
        // execute_impl already checked the owner's raw request before startup. Its
        // enable_hdr now includes the paired profile. A reconnect has a new request.
        launch_session->pyrowave_sdr_source = authoritative_launch->pyrowave_sdr_source;
        if (const int refusal = launch_session->refuse_declared_pyrowave_hdr(launch_session->enable_hdr)) {
          return refusal;
        }
      }
#endif
      capture_owner = sync.capture_owner.load();
      sync.metadata_capture_owner = capture_owner;
      sync.capture_launch = launch_session;
      capture_config.capture_generation = capture_generation;
    }
#ifdef __linux__
    if (launch_session->input_only || launch_session->watch_only ||
        rtsp_stream::session_count() != 0) {
      return 0;
    }
    session_media::pending_start_owner_scope_t pending_owner {capture_owner.get()};
    if (session_media::pending_start_cancelled(capture_owner.get())) {
      return launch_failure::refuse(503, "launch_cancelled", "The launch was cancelled on the host before capture started.", "Launch again.");
    }
    capture_config.width = launch_session->width;
    capture_config.height = launch_session->height;
    capture_config.dynamicRange = launch_session->enable_hdr ? 1 : 0;
    // HTTP admission knows the resolved launch/display rate in millihertz.
    // Use it provisionally for portal negotiation; ANNOUNCE supplies its own
    // stream rate later and may renegotiate capture independently of this rate.
    capture_config.stream_rate = video::rate::from_millihertz(launch_session->fps);
    capture_config.framerate = static_cast<int>(std::lround(launch_session->fps / 1000.0));
    std::shared_ptr<void> preparation;
    switch (video::prepare_capture_for_launch(capture_config, preparation)) {
      case video::capture_preparation_e::ready:
        break;
      case video::capture_preparation_e::no_encoder:
        // The same refusal a failed probe raises, because that is what happened: an explicit
        // encoder choice is strict, so a host whose encoder never validated has none selected.
        // Blaming the screen sharing prompt here sends someone to a dialog that never appeared.
        BOOST_LOG(warning) << "process: capture preparation refused because no encoder is selected"sv;
        video::note_launch_refused_by_probe(false);
        return 503;
      case video::capture_preparation_e::not_prepared:
        BOOST_LOG(warning) << "process: Desktop capture preparation failed or screen sharing was cancelled"sv;
        return launch_failure::refuse(503, "desktop_capture_not_prepared", "Desktop capture could not be prepared, or the screen sharing prompt on the host was declined.", "Approve the screen sharing prompt on the host desktop, or pick a Private Stream mode, which needs no prompt.");
    }
    if (session_media::pending_start_cancelled(capture_owner.get())) {
      return launch_failure::refuse(503, "launch_cancelled", "The launch was cancelled on the host before capture started.", "Launch again.");
    }
    {
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      if (_launch_session != authoritative_launch ||
          capture_generation != capture_config.capture_generation ||
          sync.capture_owner.load() != capture_owner) {
        return launch_failure::refuse(503, "session_state_changed", "Another session took over the host while this launch was being prepared.", "Launch again.");
      }
    }
    launch_session->capture_preparation.store(std::move(preparation));
    if (launch_session->is_cancelled()) {
      launch_session->cancel();
      return launch_failure::refuse(503, "launch_cancelled", "The launch was cancelled before capture started.", "Launch again.");
    }
#endif
    return 0;
  }

  std::shared_ptr<void> proc_t::cancel_capture_preparation_for_shutdown(
      const std::string &unique_id, std::string_view expected_token,
      bool can_launch, bool require_exact_token) {
#ifdef __linux__
    // Preparation holds lifecycle admission, but not this metadata mutex.
    // Check owner/admission before cancelling, including the gap before the portal
    // registers its first D-Bus request. Rejected stop requests have no effect.
    // #204: a launch still leaving Game Mode has installed nothing yet. Only its own client's
    // cancel reaches it; the coordinator holds no lifecycle lock while it waits.
    if (can_launch && prelaunch::coordinator().cancel_for_client(unique_id)) {
      return std::make_shared<int>(0);
    }
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    // Preserve the existing owner-certificate exemption from stale tokens.
    const auto identity = sync.metadata_capture_owner;
    if (can_launch && _launch_session && !unique_id.empty() &&
        boost::iequals(_launch_session->unique_id, unique_id) &&
        identity == sync.capture_owner.load()) {
      struct fence_t {
        std::shared_ptr<const char> identity;
        session_media::pending_start_cancel_owner_t cancellation;
      };
      auto cancellation = session_media::cancel_pending_starts(identity.get());
      return std::make_shared<fence_t>(std::move(identity), std::move(cancellation));
    }
#endif
    return {};
  }

  bool proc_t::raise_session_for_admitted_launch(std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
#ifdef __linux__
    if (session_media::pending_start_cancelled(session_lifecycle_sync().capture_owner.load().get())) {
      return false;
    }
#endif
    if (launch_session->is_cancelled() || _session_lifecycle_gate->stop_in_progress()) {
      return false;
    }
    if (!rtsp_stream::launch_session_raise(std::move(launch_session))) {
      return false;
    }
    stream::session::cancel_disconnect_resume_timeout();
    return true;
  }

  std::optional<std::uint64_t> proc_t::capture_session_launch_generation() const {
    return _session_lifecycle_gate->capture_launch_generation();
  }

  bool proc_t::try_begin_session_launch(std::uint64_t expected_generation) {
    auto capture_owner = std::make_shared<const char>();
    if (!_session_lifecycle_gate->try_begin_rtsp_launch(expected_generation, [&]() {
          session_lifecycle_sync().capture_owner.store(capture_owner);
        })) {
      return false;
    }
    if (rtsp_stream::session_snapshot({}).pending_sessions > 0) {
      finish_session_launch();
      return false;
    }
    // #204: a session-end restore that runs outside the lifecycle lock holds the gate's restore
    // fence, so try_begin_rtsp_launch() above already refused this launch while it is owned.
    // A late cancellation fence from an earlier request cannot poison this
    // launch, even when both requests refer to the same running app.
    return true;
  }

  void proc_t::finish_session_launch() {
    auto &sync = session_lifecycle_sync();
    std::shared_ptr<const char> committed_owner;
    {
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      committed_owner = sync.metadata_capture_owner;
    }
    // Failed admission may never install new metadata. Restore its prior owner
    // before opening the gate, so a rejected request cannot strand that app.
    _session_lifecycle_gate->finish_launch([&]() {
      sync.capture_owner.store(committed_owner);
    });
  }

  bool proc_t::try_begin_rtsp_setup(std::uint64_t expected_generation) {
    return _session_lifecycle_gate->try_begin_rtsp_setup(expected_generation);
  }

  void proc_t::finish_rtsp_setup() {
    _session_lifecycle_gate->finish_rtsp_setup();
  }

  std::unique_lock<std::recursive_mutex> proc_t::acquire_session_lifecycle_lock() const {
    return std::unique_lock<std::recursive_mutex> {session_lifecycle_sync().mutex};
  }

#ifdef __linux__
  void proc_t::stop_steam_big_picture_input_guard() {
    auto runtime = std::move(_steam_big_picture_guard);
    if (!runtime) {
      return;
    }

    runtime->stop_requested.store(true, std::memory_order_release);
    if (runtime->worker.joinable()) {
      runtime->worker.join();
    }
    BOOST_LOG(info) << "steam_input_guard: stopped"sv;
  }

  std::shared_ptr<const steam_big_picture_guard_snapshot_t> proc_t::snapshot_steam_big_picture_input_guard(
    bool use_cage_compositor,
    bool mirror_desktop,
    bool nested_wsi_session
  ) const {
    if (!steam_big_picture_input_guard_enabled(_app, use_cage_compositor, mirror_desktop, nested_wsi_session)) {
      return {};
    }

    auto snapshot = std::make_shared<steam_big_picture_guard_snapshot_t>();
    snapshot->log_path = steam_game_process_log_path(_app, _env);
    if (snapshot->log_path.empty()) {
      BOOST_LOG(warning) << "steam_input_guard: HOME is unavailable; compatibility guard disabled"sv;
      return {};
    }
    const auto log_snapshot = snapshot_steam_game_process_log(snapshot->log_path);
    if (log_snapshot.status == steam_game_process_log_snapshot_status_e::error) {
      BOOST_LOG(warning) << "steam_input_guard: initial Steam log metadata is uncertain; compatibility guard disabled: "sv
                         << log_snapshot.error.message();
      return {};
    }
    snapshot->identity = log_snapshot.identity;
    snapshot->offset = log_snapshot.offset;
    return snapshot;
  }

  void proc_t::start_steam_big_picture_input_guard(
    const boost::process::v1::environment &launch_env,
    std::shared_ptr<const steam_big_picture_guard_snapshot_t> snapshot
  ) {
    stop_steam_big_picture_input_guard();
    if (!snapshot) {
      return;
    }

    const auto reference_command = !_app.detached.empty() ? _app.detached.front() :
                                   !_app.cmd.empty() ? _app.cmd : "steam"s;
    auto runtime = std::make_shared<steam_big_picture_guard_runtime_t>();
    const steam_big_picture_action_dispatch_t dispatch_action = [reference_command, launch_env](std::string_view action) {
      auto action_env = launch_env;
      if (stream_runtime::labwc::is_running()) {
        session_launch_linux::apply_labwc_child_env(action_env, nullptr);
      }
      return dispatch_steam_big_picture_action(reference_command, action, action_env);
    };
    try {
      runtime->worker = std::thread([runtime, snapshot, dispatch_action]() {
        run_steam_big_picture_input_guard(
          runtime,
          snapshot->log_path,
          snapshot->identity,
          snapshot->offset,
          dispatch_action
        );
      });
    } catch (const std::exception &e) {
      BOOST_LOG(warning) << "steam_input_guard: could not start watcher; compatibility guard disabled: "sv
                         << e.what();
      return;
    } catch (...) {
      BOOST_LOG(warning) << "steam_input_guard: could not start watcher; compatibility guard disabled"sv;
      return;
    }
    _steam_big_picture_guard = std::move(runtime);
  }
#endif

#ifdef __linux__
  namespace {
    /**
     * Publish the pre-override host display policy, so the surfaces that tell a
     * client what to ask for keep answering for the host while this session's
     * override holds the live config rewritten. terminate_impl retires it.
     */
    void remember_host_display_default(const proc_t &proc) {
      stream_display_policy::remember_host_default(
        stream_display_policy::legacy_booleans_t {
          proc.initial_headless_mode,
          proc.initial_use_cage_compositor,
          proc.initial_prefer_gpu_native_capture,
        },
        proc.initial_stream_mode,
        proc.initial_capture
      );
    }

    platf::epic::title_t epic_process_title(const epic_library::installation_t &title) {
      return {title.identity.namespace_id, title.identity.item_id, title.identity.artifact_id,
        title.install_dir, title.launch_executable, title.data_root, title.platform};
    }

    int admit_private_epic(const epic_library::installation_t &title, const platf::epic::launcher_proof_t *proof) {
      std::string reason;
      // Setup step (N2, accepted for now): the launcher proof lives in memory only, so it is
      // needed again after every Polaris restart and every Epic update.
      if (!proof || !platf::epic::verify_launcher(*proof, reason))
        return launch_failure::refuse(503, "epic_launcher_proof_required", "Polaris needs to see Epic open on the host desktop once before a Private Stream.",
          "Open Epic once on the host desktop and scan Epic in the Polaris Library, then quit Epic completely and try Private Stream again. Repeat this after Polaris restarts or Epic updates.");
      std::string owner_blocker_label, owner_blocker_reason;
      const auto launchers = platf::epic::launcher_instances(reason, proof, &owner_blocker_label, &owner_blocker_reason);
      if (!launchers) {
        BOOST_LOG(info) << "Epic Private Stream: launcher census unknown: "sv << reason;
        // N4: an AppImage that is not the retained launcher cannot be told apart from Epic.
        if (reason == "launcher_census_unresolved") {
          // Whether the host console gets the blocker's name, and if not, the name pass's fixed reason code.
          // The name itself never reaches the journal (#588).
          if (owner_blocker_label.empty())
            BOOST_LOG(info) << "Epic Private Stream: AppImage blocker not named: "sv << owner_blocker_reason;
          else
            BOOST_LOG(info) << "Epic Private Stream: AppImage blocker named for the host console"sv;
          return launch_failure::refuse(503, "epic_other_appimage_running", "Another AppImage app is running on the host, and Polaris can't tell it apart from Epic.",
            "Quit other AppImage apps on the host, then try Private Stream again, or use Mirror Desktop.",
            owner_blocker_label.empty() ? std::nullopt : std::make_optional(owner_blocker_label + " (an AppImage) is running; quit it to use Private Stream."));
        }
        if (reason == "launcher_inventory_incomplete")
          return launch_failure::refuse(503, "epic_protected_process_unplaced", "A protected program on the host isn't a recognised session or system process, so Polaris can't confirm Epic is closed.",
            "Quit Epic and any app that hides its process details on the host, then try again, or use Mirror Desktop.");
        return launch_failure::refuse(503, "epic_launcher_inventory_unknown", "Polaris cannot verify that Epic is completely closed for this user.",
          "Quit Epic and other AppImages on the host, check process visibility, then try again or use Mirror Desktop.");
      }
      if (*launchers != 0)
        return launch_failure::refuse(409, "epic_open_on_desktop", "Epic is already running for this user. A private request could reach that existing launcher.",
          "Quit Epic completely on the host to play privately, or use Mirror Desktop.");
      const auto absent = platf::epic::title_runtime_absent(epic_process_title(title), reason);
      if (!absent) {
        BOOST_LOG(info) << "Epic Private Stream: game runtime census unknown: "sv << reason;
        // N3, accepted for now: a missing or unreadable prefix cannot be checked. A first play makes one.
        if (reason == "title_prefix_unavailable")
          return launch_failure::refuse(503, "epic_first_play_in_mirror", "This game's Wine prefix is missing or can't be read on this host, so Polaris can't check it for Private Stream.",
            "If you haven't played it on this host yet, play it once in Mirror Desktop to create its prefix, then quit it and Epic, and try Private Stream again.");
        if (reason == "title_runtime_inventory_incomplete")
          return launch_failure::refuse(503, "epic_protected_process_unplaced", "A protected program on the host isn't a recognised session or system process, so Polaris can't confirm this game is closed.",
            "Close this game and any app that hides its process details on the host, then try again, or use Mirror Desktop.");
        return launch_failure::refuse(503, "epic_runtime_inventory_unknown", "The requested game's runtime or prefix could not be checked completely.",
          "Open Epic on the host, finish this game's setup or update, then close the game and Epic completely before trying again.");
      }
      if (!*absent)
        return launch_failure::refuse(409, "epic_game_already_running", "The requested game or its exact prefix server is still running.",
          "Close that game and let its runtime exit on the host, or use Mirror Desktop.");
      if (!platf::epic::verify_launcher(*proof, reason))
        return launch_failure::refuse(503, "epic_launcher_proof_changed", "The retained Epic launcher executable changed during admission.",
          "Open Epic on the host desktop, scan the official library again, then quit Epic before retrying Private Stream.");
      return 0;
    }

    struct epic_request_window_t {
      std::uint64_t lower, upper;
    };

    // The boot clock in /proc start-time ticks, the unit an Epic request window is kept in.
    std::optional<std::uint64_t> epic_boottime_ticks() {
      timespec now {};
      const auto hz = sysconf(_SC_CLK_TCK);
      if (hz <= 0 || hz > 1'000'000'000L || clock_gettime(CLOCK_BOOTTIME, &now) != 0 ||
          now.tv_sec <= 0 || now.tv_nsec < 0 || now.tv_nsec >= 1'000'000'000L) return std::nullopt;
      const auto seconds = static_cast<std::uint64_t>(now.tv_sec);
      const auto ticks = static_cast<std::uint64_t>(hz);
      if (seconds > (UINT64_MAX - ticks) / ticks) return std::nullopt;
      return seconds * ticks + static_cast<std::uint64_t>(now.tv_nsec) * ticks / 1'000'000'000;
    }

    std::optional<epic_request_window_t> epic_request_birth_window() {
      // This is sampled BEFORE requesting startup, not an invented URI-dispatch timestamp.
      const auto lower = epic_boottime_ticks();
      const auto hz = sysconf(_SC_CLK_TCK);
      if (!lower || hz <= 0) return std::nullopt;
      const auto span = 30 * static_cast<std::uint64_t>(hz);
      if (*lower == 0 || *lower > UINT64_MAX - span) return std::nullopt;
      return epic_request_window_t {*lower, *lower + span};
    }

    std::string epic_private_kiosk_command(const std::filesystem::path &directory, const std::string &command) {
      const auto quote = [](const std::string &text) {
        return "'" + boost::replace_all_copy(text, "'", "'\\''") + "'";
      };
      // The existing kiosk shell has no cwd parameter. This exec-only shell changes cwd
      // without changing Polaris's process-wide directory or creating an on-disk wrapper.
      return "/bin/sh -c " + quote("cd -- " + quote(directory.string()) + " && exec " + command);
    }

    /**
     * A private Epic session's startup client. An AppImage's runtime cannot mount inside strict
     * gamepad isolation, so that one case gets the stage. Every other is the plain kiosk command.
     */
    std::string epic_private_startup_command(const std::filesystem::path &launcher, const epic_library::installation_t &title,
      const std::string &game_cmd, bool appimage_under_isolation, const std::function<std::string(const std::string &)> &isolate) {
      return appimage_under_isolation ? epic_library::appimage_stage_command(launcher, title.install_dir, title.identity, isolate) :
                                        isolate(epic_private_kiosk_command(title.install_dir, game_cmd));
    }
  }  // namespace

  #ifdef POLARIS_TESTS
  std::string epic_private_startup_command_for_tests(const std::filesystem::path &launcher, const epic_library::installation_t &title,
    const std::string &game_cmd, bool appimage_under_isolation, const std::function<std::string(const std::string &)> &isolate) {
    return epic_private_startup_command(launcher, title, game_cmd, appimage_under_isolation, isolate);
  }
  #endif
#endif

  int proc_t::execute_impl(
    const ctx_t& app,
    std::shared_ptr<rtsp_stream::launch_session_t> launch_session,
    bool no_active_sessions_at_launch
  ) {
    // Existing process-wide opt-in setup, before the first launch policy and history scope.
    // Later capture/encoder setup calls reuse the same recorder and its original budgets.
    vrr_trace::start_from_environment();
    // Capture outside the lifecycle mutex; publication alone takes its existing lock.
    if (app.source == "epic_launcher") remember_epic_launcher(platf::epic::capture_origin_t::launch_discovery);
    auto &sync = session_lifecycle_sync();
    std::unique_lock<std::recursive_mutex> lifecycle_lock(sync.mutex);
#ifdef __linux__
    std::optional<epic_library::installation_t> epic_title;
    std::optional<std::string> epic_command;
    bool epic_private = false;
    if (app.source == "epic_launcher") {
      const auto selection = resolve_launch_selection_for_app(app, launch_selection_request_from_session(*launch_session));
      if (selection.refusal) return selection.refusal;
      epic_private = selection.selection == "headless_stream" &&
        (app.launch_as == "headless_stream" || (launch_session->client_selected_topology && launch_session->stream_mode == "headless_stream"));
      if ((!epic_private && selection.selection != "desktop_display") || platf::game_mode_host::session_live() ||
          !launch_session->worker_profile_key.empty() || !launch_session->worker_library_target.empty() ||
          (launch_session->client_selected_topology && launch_session->stream_mode != selection.selection) ||
          (launch_session->resolved_profile_from_client && launch_session->expected_stream_mode != selection.selection)) {
        return launch_failure::refuse(409, "epic_preview_mode_unavailable", "Epic Preview requires Mirror Desktop or an explicit labwc Private Stream.",
          "Choose Mirror Desktop or labwc Private Stream. Host Virtual Display, Gamescope, Game Mode and Spaces are unavailable for this provider.");
      }
      epic_title = epic_library::resolve_saved(game_library::library_home_roots(), app.epic_identity);
      if (!epic_title) return launch_failure::refuse(503, "epic_installation_unavailable", "This Epic installation is incomplete, changed or unavailable.", "Open Epic on the desktop, finish any update, then scan the library again.");
      std::string reason;
      if (epic_private) {
        if (const auto refusal = admit_private_epic(*epic_title, _epic_launcher_proof ? &*_epic_launcher_proof : nullptr)) return refusal;
        epic_command = epic_library::launch_command(_epic_launcher_proof->path(), epic_title->identity);
      } else {
        const auto launcher = platf::epic::desktop_launcher_executable(reason);
        if (!launcher || !platf::epic::desktop_launcher_running(reason))
          return launch_failure::refuse(503, "epic_desktop_launcher_required", "Epic must already be running on the host desktop.", "Open the official Epic Linux Preview on the desktop, then launch this game again.");
        epic_command = epic_library::launch_command(*launcher, epic_title->identity);
      }
    }
#else
    if (app.source == "epic_launcher") return launch_failure::refuse(501, "epic_linux_only", "Epic Preview requires a Linux host.", "Use the official Linux Preview on a Linux desktop.");
#endif
    if (_app_id == input_only_app_id) {
      terminate_impl(false, false);
      std::this_thread::sleep_for(1s);
    } else {
      // Ensure starting from a clean slate
      terminate_impl(false, false);
    }

#ifdef __linux__
    if (linux_desktop_takeover && linux_desktop_takeover->active) {
      BOOST_LOG(error) << "process: refusing launch while Desktop Takeover recovery remains incomplete"sv;
      return launch_failure::refuse(503, "desktop_takeover_recovery_pending", "The previous Desktop Takeover session has not finished restoring the host display.", "Wait for the host display to come back, then launch again; if it never does, restart Polaris on the host.");
    }
    if (linux_vdisplay) {
      BOOST_LOG(error) << "process: refusing launch while a prior Linux virtual display still has recovery authority"sv;
      return launch_failure::refuse(503, "virtual_display_recovery_pending", "The previous Host Virtual Display has not finished tearing down.", "Wait a few seconds and launch again; if it persists, restart Polaris on the host.");
    }
    if (_retained_steam_shutdown) {
      BOOST_LOG(error) << "process: refusing launch while a retained Steam singleton shutdown remains incomplete"sv;
      return launch_failure::refuse(503, "steam_shutdown_pending", "Desktop Steam is still shutting down on the host from the previous launch.", "Wait for Steam to exit on the host, then launch again.");
    }
    if (isolated_session_generation_blocks_launch(
          _session_used_cage_compositor,
          !_session_instance_id.empty()
        )) {
      // A teardown that could not prove exact-generation cleanup retained the
      // generation. Re-validate it now rather than refusing every launch
      // until restart: the unreadable stragglers that latched it usually exit
      // with their tree, and once the snapshot completes the retained
      // processes (if any) are terminated right here.
      const bool retained_session_owned_cage = _session_used_cage_compositor;
      // A retained private Epic generation keeps its cgroup fence (#582).
      const bool generation_reaped = !_session_instance_id.empty() &&
                                     terminate_isolated_session_processes(
                                       _session_instance_id,
                                       "re-validated at next launch"sv,
                                       retained_session_owned_cage ? nullptr : &_detached_child_pidfds,
                                       std::chrono::milliseconds(2s),
                                       nullptr,
                                       _epic_private_requested ? std::make_optional(epic_private_session_cgroup()) : std::nullopt
                                     );
      const bool reaped = generation_reaped &&
                          (retained_session_owned_cage || _detached_child_authority_complete);
      if (!reaped) {
        BOOST_LOG(error) << "process: refusing launch while an incompletely cleaned isolated session generation remains"sv;
        return launch_failure::refuse(503, "previous_session_cleanup_pending", "Processes from the previous private session are still running on the host.", "Wait a moment and launch again; if it persists, restart Polaris on the host.");
      }
      BOOST_LOG(warning) << "process: reaped a retained isolated session generation at launch"sv;
      if (retained_session_owned_cage) {
        finalize_isolated_session_runtime(true);
      }
      _session_instance_id.clear();
      _session_used_cage_compositor = false;
      _session_used_gamescope_runtime = false;
      _detached_child_authority_complete = true;
      _exact_generation_cleanup_complete = true;
    }
    if (!_detached_child_pidfds.empty()) {
      BOOST_LOG(error) << "process: refusing launch while tracked detached child authority remains"sv;
      return launch_failure::refuse(503, "previous_session_cleanup_pending", "Processes from the previous session are still being tracked on the host.", "Wait a moment and launch again; if it persists, restart Polaris on the host.");
    }
#endif

    // An entry imported from a ROM folder runs the emulator as this host has it now. The
    // command saved at import names whatever was installed then, and an emulator that was
    // missing is saved under its bare binary name, which a later Flatpak never provides.
    // Refuse before any session state changes rather than start an empty private session.
#ifdef __linux__
    std::string catalog_launch_command;
    const bool local_game = app.cmd.starts_with("polaris --catalog-local-game ");
    if (!app.catalog_file_binding.empty()) {
      const auto target = app.cmd.substr(app.cmd.rfind(' ') + 1);
      try {
        const auto binding = nlohmann::json::parse(app.catalog_file_binding);
        const char *home = std::getenv("HOME");
        if (!home) throw std::invalid_argument("Player home unavailable");
        if (local_game) library_catalog::local_games::validate_or_launch(binding,target,home,false);
        else {
          (void)library_catalog::eden_saved_arguments(binding,target);
          if (!library_catalog::installed_source_program(home,binding.at("installation").get<std::string>(),"eden"))
            throw std::invalid_argument("Eden installation unavailable");
        }
      } catch (const std::exception &) {
        if (local_game) return launch_failure::refuse(503, "catalog_game_unavailable", "The saved game or its launcher is unavailable.",
            "Check the installation and review this game again in Library.");
        return launch_failure::refuse(503, "eden_game_unavailable", "Eden or the selected game file is unavailable.",
                                      "Check the saved installation and review the game in Library.");
      }
      try {
        catalog_launch_command = library_catalog::eden_host_command(target,local_game);
      } catch (const std::exception &) {
        return launch_failure::refuse(503, "eden_host_unavailable", "Polaris could not locate its running executable.",
                                      "Restart Polaris, then try the saved game again.");
      }
    }
#endif
    std::optional<std::string> resolved_emulator_command;
    if (const auto emulator_launch = resolve_emulator_entry_launch(app)) {
      if (emulator_launch->install.kind == emulator_library::install_e::missing) {
        const auto reason = emulator_library::missing_install_reason(*emulator_launch->preset, emulator_launch->install, app.name);
        BOOST_LOG(error) << "process: refusing launch of ["sv << app.name << "]: "sv << reason.message;
        return launch_failure::refuse(503, "emulator_not_installed", reason.message, reason.action);
      }
      if (emulator_launch->command != app.cmd) {
        BOOST_LOG(info) << "process: launching ["sv << app.name << "] with the installed "sv << emulator_launch->preset->label
                        << " ("sv << emulator_library::install_name(emulator_launch->install.kind) << ") instead of the saved command"sv;
        resolved_emulator_command = emulator_launch->command;
      }
    }

    // An entry whose program or working folder is gone (a game build replaced by a newer one) used to
    // start, exit at once inside its wrapper and end the session with nothing naming the cause.
    if (const auto &command = resolved_emulator_command ? *resolved_emulator_command : app.cmd;
        app.source != "epic_launcher" && !command.empty()) {
      const auto on_disk = [](const std::string &path) {
        std::error_code error;
        return std::filesystem::status(path, error).type() != std::filesystem::file_type::not_found;
      };
      if (const auto missing = missing_launch_path(command, app.working_dir, on_disk)) {
        const std::string what = missing->working_folder ? "working folder" : "program";
        BOOST_LOG(error) << "process: refusing launch of ["sv << app.name << "]: its "sv << what << " ["sv << missing->path << "] does not exist"sv;
        return launch_failure::refuse(
          503,
          missing->working_folder ? "app_working_folder_missing" : "app_program_missing",
          "The " + what + " for \"" + app.name + "\" is not on the host: " + missing->path + ".",
          missing->working_folder ? "Point the app's working directory at a folder that exists, or clear it, then launch again." :
                                    "Point the app's command at where the program is now, then launch again."
        );
      }
    }

    // Resolve hard output capabilities only after the previous generation has
    // been torn down, but before installing any state for the new generation.
    // /resume calls this same helper immediately before admitting its RTSP
    // session, so neither launch verb can bypass exact-envelope validation.
    const auto client_profile = client_profiles::get_client_profile(launch_session->device_name);
    if (const auto validation_error =
          validate_resolved_launch_profile_for_app(app, launch_session, client_profile)) {
      return validation_error;
    }

    this->initial_encoder = config::video.encoder;

#ifdef __linux__
    if (app_desktop_mirror_applies(app, *launch_session)) {
      if (!launch_session->mirror_desktop || launch_session->virtual_display) {
        BOOST_LOG(info) << "process: app launch semantic selects desktop mirroring for ["sv
                        << app.name << "]; ignoring virtual-display preference for this session"sv;
      }
    }
    // Resolve and apply the exact topology before installing a new process
    // generation. Availability is allowed to change after /optimize and HTTP
    // parsing, so this is the final fail-closed gate immediately before launch.
    const bool virtual_display_requested_before_mode = launch_session->virtual_display;
    const auto configured_session_mode = stream_display_policy::configured_selection();
    const bool host_private = stream_display_policy::host_default_provides_private_display();
    const auto resolved_selection = resolve_launch_selection_for_app(
      app, launch_selection_request_from_session(*launch_session));
    if (resolved_selection.refusal) return resolved_selection.refusal;
    auto session_mode = resolved_selection.selection;
    // Refuse a Game Mode-incompatible pin before mirror semantics rewrite the
    // session. Host default and Mirror Desktop retain the Game Mode screen.
    apply_app_display_semantics(app, *launch_session);
    _session_started_in_game_mode = platf::game_mode_host::session_live();
    if (session_mode.empty()) {
      session_mode = configured_session_mode;
    }
    if (!session_mode.empty() && session_mode != configured_session_mode) {
      // Name the inputs that moved this session off the host's own topology.
      // Without this line a silent promotion is indistinguishable in the log
      // from a choice the operator made, which is how one shipped for six
      // releases. Printed before the flags below are rewritten from the result.
      BOOST_LOG(info) << "process: session topology ["sv << session_mode
                      << "] differs from the host default ["sv << configured_session_mode
                      << "]; requested=["sv << launch_session->stream_mode
                      << "] launch_as=["sv << app.launch_as << ']'
                      << " launch_virtual_display="sv << (launch_session->virtual_display ? 1 : 0)
                      << " user_locked="sv << (launch_session->user_locked_virtual_display ? 1 : 0)
                      << " private_host="sv << (host_private ? 1 : 0);
    }
    if (!session_mode.empty()) {
      launch_session->virtual_display =
        session_mode == stream_display_policy::k_host_virtual_display ||
        session_mode == stream_display_policy::k_desktop_takeover;
    }
    if (launch_session->resolved_profile_from_client &&
        (launch_session->expected_stream_mode.empty() ||
         launch_session->expected_stream_mode != session_mode)) {
      BOOST_LOG(warning) << "process: rejecting exact resolved profile because expected topology ["sv
                         << launch_session->expected_stream_mode
                         << "] no longer matches final topology ["sv << session_mode << ']';
      return 409;
    }

    if (const auto refusal = prepare_host_virtual_capture_for_launch(app,
          launch_selection_t {session_mode, resolved_selection.pinned, 0}, launch_session->watch_only)) return refusal;

    // Snapshot the host policy before a session-scoped override. On a rejected
    // legacy request, restore this snapshot and retain the documented host-
    // default fallback. Exact resolved profiles never receive that fallback.
    {
      auto &linux_display = config::video.linux_display;
      this->initial_stream_mode = linux_display.stream_mode;
      this->initial_private_runtime = linux_display.private_runtime;
      this->initial_headless_swap_mode = linux_display.headless_swap_mode;
      this->initial_streaming_output = linux_display.streaming_output;
      this->initial_primary_output = linux_display.primary_output;
      this->initial_capture = config::video.capture;
      this->initial_headless_mode = linux_display.headless_mode;
      this->initial_use_cage_compositor = linux_display.use_cage_compositor;
      this->initial_prefer_gpu_native_capture = linux_display.prefer_gpu_native_capture;
      this->initial_auto_manage_displays = linux_display.auto_manage_displays;
    }
    this->initial_display = config::video.output_name;
    this->initial_color_range = config::video.color_range;
    this->initial_nvenc_tune = config::video.nvenc_tune;
    this->initial_video_config_saved = true;
    this->initial_linux_display_saved = false;

    const auto restore_prelaunch_display_policy = [this]() {
      auto &linux_display = config::video.linux_display;
      linux_display.stream_mode = initial_stream_mode;
      linux_display.private_runtime = initial_private_runtime;
      linux_display.headless_swap_mode = initial_headless_swap_mode;
      linux_display.streaming_output = initial_streaming_output;
      linux_display.primary_output = initial_primary_output;
      linux_display.headless_mode = initial_headless_mode;
      linux_display.use_cage_compositor = initial_use_cage_compositor;
      linux_display.prefer_gpu_native_capture = initial_prefer_gpu_native_capture;
      linux_display.auto_manage_displays = initial_auto_manage_displays;
      config::video.capture = initial_capture;
      config::video.output_name = initial_display;
      config::video.color_range = initial_color_range;
      config::video.nvenc_tune = initial_nvenc_tune;
      stream_display_policy::forget_host_default();
    };

    bool session_mode_applied = false;
    if (!session_mode.empty()) {
      std::string mode_error;
      bool session_mode_failed =
        !stream_display_policy::selection_valid_fresh(session_mode, mode_error);
      if (!session_mode_failed &&
          !stream_display_policy::selection_companion_state_matches(session_mode)) {
        if (stream_display_policy::apply_selection(session_mode, mode_error)) {
          // Rewrites capture for this session and says what it set aside, measured against
          // polaris.conf as loaded rather than a live value a Host Virtual Display load replaced.
          stream_display_policy::apply_capture_for_session_transition(configured_session_mode, session_mode);
          this->initial_linux_display_saved = true;
          remember_host_display_default(*this);
          session_mode_applied = true;
          BOOST_LOG(info) << "process: final session stream mode override ["sv << session_mode
                          << "] applied in-memory after optimization; host default restored at teardown"sv;
        } else {
          session_mode_failed = true;
        }
      }
      if (session_mode_failed) {
        restore_prelaunch_display_policy();
        platf::reevaluate_capture_sources();
        if (epic_private) {
          this->initial_video_config_saved = false;
          return launch_failure::refuse(503, "epic_private_mode_unavailable", "The selected Epic Private Stream mode is unavailable.",
            "Restore the labwc Private Stream runtime or explicitly choose Mirror Desktop; no desktop launch was requested.");
        }
        if (resolved_selection.pinned) {
          this->initial_video_config_saved = false;
          return refuse_launch_as_unavailable(app, std::move(mode_error));
        }
        if (session_mode == stream_display_policy::k_host_virtual_display) {
          this->initial_video_config_saved = false;
          return launch_failure::refuse(503, "host_virtual_display_capture_unavailable", std::move(mode_error),
            "Choose Mirror Desktop or Private Stream, or make the selected Host Virtual Display provider available.");
        }
        if (launch_session->resolved_profile_from_client) {
          this->initial_video_config_saved = false;
          BOOST_LOG(warning) << "process: rejecting exact resolved session stream mode ["sv
                             << session_mode << "]: "sv << mode_error;
          return 409;
        }
        launch_session->stream_mode.clear();
        const auto rejected_session_mode = session_mode;
        const auto fallback_mode = stream_display_policy::configured_selection();
        session_mode = fallback_mode;
        launch_session->virtual_display =
          fallback_mode == stream_display_policy::k_host_virtual_display ||
          fallback_mode == stream_display_policy::k_desktop_takeover;
        BOOST_LOG(warning) << "process: session stream mode override ["sv << rejected_session_mode
                           << "] rejected: "sv << mode_error << "; using the host default"sv;
      }
    }
#else
    this->initial_display = config::video.output_name;
    this->initial_color_range = config::video.color_range;
    this->initial_nvenc_tune = config::video.nvenc_tune;
    this->initial_video_config_saved = true;
#endif

    if (launch_session->encoder_backend_explicit) {
      if (!launch_session->expected_encoder_backend.empty() &&
          launch_session->expected_encoder_backend != launch_session->encoder_backend) {
        BOOST_LOG(warning) << "process: rejecting exact resolved encoder envelope before generation install"sv;
        return 409;
      }
      const auto session_encoder = launch_session->encoder_backend == "auto" ?
        std::string {} : launch_session->encoder_backend;
      BOOST_LOG(info) << "process: session encoder override ["sv
                      << (initial_encoder.empty() ? "auto" : initial_encoder)
                      << "] -> ["sv
                      << (session_encoder.empty() ? "auto" : session_encoder)
                      << "]; host default restored at teardown"sv;
      config::video.encoder = session_encoder;
      // A remembered encoder may have been selected under a different host or
      // session policy. Clear it so this launch performs the promised live
      // validation, including when the explicit choice is Auto.
      video::reset_encoder_probe_state();
    }

#ifdef __linux__
    // Store the canonical generation identity even for a legacy launch so a
    // later exact resume compares against what this generation actually owns,
    // never against a newly changed host default.
    launch_session->expected_stream_mode = session_mode;
#endif
    ++_session_generation;
    capture_generation.generation_id = _session_generation;
#ifdef __linux__
    _session_instance_id = generate_session_token();
    _session_used_cage_compositor = false;
    _session_used_gamescope_runtime = false;
    _detached_child_authority_complete = true;
#endif
    _app = app;
#ifdef __linux__
    _epic_grant.reset(); // Replacement never carries an earlier consent forward.
    _epic_grant_revision.clear();
    _epic_title = epic_title;
    _epic_private_session.reset();
    _epic_private_request_ticks = 0;
    _epic_private_birth_upper_ticks = 0;
    _epic_private_requested = epic_private;
    _epic_private_grant_retired = false;
    _epic_private_held_image.reset();
    if (epic_command) {
      _app.cmd.clear();
      _app.detached = {*epic_command};
      _app.working_dir = epic_title->install_dir.string();
      _app.elevated = false;
      _app.terminate_on_pause = false;
    }
    _keep_desktop_steam = keep_desktop_steam(app.desktop_steam_lifetime,
      config::sunshine.keep_desktop_steam_running, session_mode, platf::game_mode_host::session_live());
    _desktop_steam_preexisting = (session_mode == "host_virtual_display" || session_mode == "desktop_display") &&
      !platf::game_mode_host::session_live() && desktop_steam_client_active_impl();
    _desktop_launched_appid.clear();
    _desktop_title_root.reset();
#endif
    if (resolved_emulator_command) {
      _app.cmd = *resolved_emulator_command;
    }
    _app_id = util::from_view(app.id);
    _app_name = app.name;
    _launch_session = launch_session;
    sync.metadata_capture_owner = sync.capture_owner.load();
    _client_session_report_recorded = false;
    _client_session_report_recorded_at = {};
    _client_session_report_recorded_unique_id.clear();
    if (_launch_session && _launch_session->session_token.empty()) {
      _launch_session->session_token = generate_session_token();
    }
    allow_client_commands = app.allow_client_commands;
#ifdef __linux__
    if (session_mode_applied) {
      platf::reevaluate_capture_sources();
    } else if (no_active_sessions_at_launch) {
      // The host default can change without a launch: a client-settings write changes it live,
      // and one made while a stream was still counted cannot re-evaluate on the spot. A list
      // evaluated for another mode enumerates the wrong compositor (#739), so evaluate again
      // before anything below asks it for capture. Never under a stream that is still capturing.
      platf::reevaluate_capture_sources_if_stale();
    }
#endif

    launch_session->width = launch_session->requested_width;
    launch_session->height = launch_session->requested_height;
    launch_session->fps = launch_session->requested_fps;
    launch_session->target_bitrate_kbps.reset();
    launch_session->target_bitrate_source.clear();
    launch_session->nvenc_tune.reset();
    launch_session->preferred_codec.reset();
    launch_session->optimization_source.clear();
    launch_session->optimization_reasoning.clear();
    launch_session->pacing_policy.clear();

    // Runtime game detection: extract Steam AppID and classify if not already set
    std::string game_category = _app.game_category;
    if (game_category.empty()) {
      std::string detected_appid = _app.steam_appid;
      if (detected_appid.empty()) {
        auto detect_from = [&](const std::string &s) {
          if (const auto detected = extract_steam_appid_from_command(s); detected) {
            detected_appid = *detected;
          }
        };
        detect_from(_app.cmd);
        if (detected_appid.empty()) {
          for (const auto &cmd : _app.detached) {
            detect_from(cmd);
            if (!detected_appid.empty()) break;
          }
        }
      }
      if (!detected_appid.empty()) {
        BOOST_LOG(debug) << "game_classifier: Detected Steam AppID "sv << detected_appid << " for \""sv << _app.name << '"';
      }
    }
    if (!game_category.empty() && game_category != "unknown") {
      BOOST_LOG(info) << "game_classifier: "sv << _app.name << " classified as "sv << game_category;
    }

    // Resolve session overrides in a strict, evidence-independent order:
    // app/display semantics -> explicit launch locks -> paired/client settings
    // -> selected deterministic preset -> capability validation. Doctor
    // history and AI output are deliberately absent from this path.
    const auto launch_preset = launch_profile::normalize_preset(launch_session->profile_preference);
    optimization_locks_t optimization_locks;
    optimization_locks.display_mode =
      launch_session->user_locked_display_mode || !launch_session->enable_sops || launch_preset != "stability";
    // Topology is never a launch-preset field. Only explicit app/client display
    // semantics below may select it.

    resolved_session_optimization_t resolved_optimization;
    std::optional<bool> client_profile_hdr;
    if (launch_session->paired_target_bitrate_kbps.has_value()) {
      resolved_optimization.target_bitrate_kbps = *launch_session->paired_target_bitrate_kbps;
      resolved_optimization.bitrate_source = "paired_client";
      note_layer(resolved_optimization, "paired_client");
      BOOST_LOG(info) << "Client profile: overriding bitrate to "sv
                      << *launch_session->paired_target_bitrate_kbps << " kbps";
    }

    if (client_profile) {
      BOOST_LOG(info) << "Applying client profile for \""sv << launch_session->device_name << '"';

      if (!client_profile->output_name.empty()) {
        BOOST_LOG(info) << "Client profile: overriding output_name to \""sv << client_profile->output_name << '"';
        config::video.output_name = client_profile->output_name;
      }

      if (!client_profile->virtual_display_mode.empty()) {
        // Only the display this launch may create, never the stream. They were the same number
        // until now, which is why a device streaming 1920x1080 to save bandwidth was handed a
        // 16:9 screen to put a 16:10 desktop on.
        launch_session->virtual_display_mode = client_profile->virtual_display_mode;
        BOOST_LOG(info) << "Client profile: virtual displays for this client are "sv
                        << client_profile->virtual_display_mode;
      }

      if (client_profile->virtual_display_scale > 0.0) {
        launch_session->virtual_display_scale = client_profile->virtual_display_scale;
        BOOST_LOG(info) << "Client profile: virtual displays for this client are made at scale "sv
                        << client_profile->virtual_display_scale;
      }

      if (client_profile->color_range.has_value()) {
        optimization_locks.color_range = true;
        resolved_optimization.color_range = client_profile->color_range;
        resolved_optimization.color_range_source = "client_profile";
        note_layer(resolved_optimization, "client_profile");
        BOOST_LOG(info) << "Client profile: overriding color_range to "sv << client_profile->color_range.value();
        config::video.color_range = client_profile->color_range.value();
      }

      if (client_profile->hdr.has_value()) {
        client_profile_hdr = client_profile->hdr;
        BOOST_LOG(info) << "Client profile: supplying paired HDR preference "sv
                        << (client_profile->hdr.value() ? "enabled"sv : "disabled"sv);
      }
    }

    launch_profile::request_t preset_request;
    preset_request.device_name = launch_session->device_name;
    preset_request.app_name = _app.name;
    preset_request.preset = launch_preset;
    preset_request.requested_width = launch_session->requested_width;
    preset_request.requested_height = launch_session->requested_height;
    preset_request.requested_fps = launch_session->requested_fps;
    preset_request.host_max_fps = launch_session->host_max_fps;
    preset_request.display_locked = optimization_locks.display_mode;
    preset_request.paired_bitrate_kbps = launch_session->paired_target_bitrate_kbps;
    preset_request.explicit_bitrate_kbps = launch_session->explicit_target_bitrate_kbps;
    preset_request.bitrate_locked = launch_session->explicit_target_bitrate_kbps.has_value();
    if (config::video.max_bitrate > 0) {
      preset_request.configured_bitrate_kbps = config::video.max_bitrate;
    }
    preset_request.hdr_requested = launch_session->enable_hdr;
    preset_request.hdr_locked = launch_session->resolved_profile_from_client;
    preset_request.client_profile_hdr = client_profile_hdr;
    preset_request.client_reports_hdr10_display =
      launch_session && launch_session->client_reports_hdr10_display;
    preset_request.host_hdr_capable = launch_session->host_hdr_capable;
    if (resolved_optimization.color_range) {
      preset_request.color_range = resolved_optimization.color_range;
    }

    const auto preset_resolution = launch_profile::resolve(preset_request);
    const auto resolved_field_source = [&](std::string_view field) -> std::string {
      const auto it = preset_resolution.fields.find(std::string {field});
      return it != preset_resolution.fields.end() && it->is_object() ?
        it->value("source", std::string {}) : std::string {};
    };
    const auto resolved_field_reason = [&](std::string_view field) -> std::string {
      const auto it = preset_resolution.fields.find(std::string {field});
      return it != preset_resolution.fields.end() && it->is_object() ?
        it->value("reason_code", std::string {}) : std::string {};
    };
    // Record why HDR ended up where it did, so Doctor can say so later. A saved setting that
    // turns HDR off stops the client ever requesting it, which means every capability-based
    // check downstream stays silent and the user is left with no explanation at all.
    stream_stats::update_hdr_policy(
      preset_resolution.hdr,
      resolved_field_reason("hdr"),
      launch_session->device_name
    );
    resolved_optimization.display_mode = parsed_display_mode_t {
      preset_resolution.width,
      preset_resolution.height,
      preset_resolution.fps,
    };
    resolved_optimization.display_mode_source = resolved_field_source("display_mode");
    if (vrr_trace::enabled()) {
      auto &policy = launch_session->trace_display_policy;
      policy.available = true;
      policy.requested_fps_milli = launch_session->requested_fps;
      policy.resolved_fps_milli = preset_resolution.fps;
      policy.display_mode_source = vrr_trace::policy_source(resolved_optimization.display_mode_source);
      policy.target_fps_source = vrr_trace::policy_source(resolved_field_source("target_fps"));
      policy.width_source = vrr_trace::policy_source(resolved_field_source("display_width"));
      policy.height_source = vrr_trace::policy_source(resolved_field_source("display_height"));
    }
    resolved_optimization.target_bitrate_kbps = preset_resolution.target_bitrate_kbps;
    resolved_optimization.bitrate_source = resolved_field_source("target_bitrate_kbps");
    resolved_optimization.bitrate_reason = resolved_field_reason("target_bitrate_kbps");
    resolved_optimization.preferred_codec = preset_resolution.preferred_codec;
    resolved_optimization.preferred_codec_source = resolved_field_source("preferred_codec");
    resolved_optimization.nvenc_tune = preset_resolution.nvenc_tune;
    resolved_optimization.nvenc_tune_source = resolved_field_source("nvenc_tune");
    resolved_optimization.hdr = preset_resolution.hdr;
    resolved_optimization.hdr_source = resolved_field_source("hdr");
    note_layer(resolved_optimization, "deterministic_preset_v1");
    note_reasoning(
      resolved_optimization,
      "The " + launch_profile::preset_label(launch_preset) +
      " launch preset was resolved without Doctor history or AI settings."
    );
    resolved_optimization.confidence = "deterministic";
    resolved_optimization.cache_status = "not_applicable";
    resolved_optimization.recommendation_version = launch_profile::k_policy_version;

    if (!optimization_locks.display_mode && resolved_optimization.display_mode.has_value()) {
      const parsed_display_mode_t requested_display_mode {
        static_cast<int>(launch_session->requested_width),
        static_cast<int>(launch_session->requested_height),
        launch_session->requested_fps,
      };
      const auto normalized_display_mode =
        clamp_optimized_display_mode_to_client_request(
          *resolved_optimization.display_mode,
          requested_display_mode
        );

      if (!display_modes_equal(normalized_display_mode, *resolved_optimization.display_mode)) {
        BOOST_LOG(info) << "session_optimization: normalized display_mode from "sv
                        << format_display_mode(*resolved_optimization.display_mode)
                        << " to "sv << format_display_mode(normalized_display_mode)
                        << " to respect explicit client request "sv << format_display_mode(requested_display_mode);
        if (vrr_trace::enabled()) {
          auto &policy = launch_session->trace_display_policy;
          policy.display_mode_source = vrr_trace::policy_source_e::runtime_policy;
          if (normalized_display_mode.fps != resolved_optimization.display_mode->fps)
            policy.target_fps_source = vrr_trace::policy_source_e::runtime_policy;
          if (normalized_display_mode.width != resolved_optimization.display_mode->width)
            policy.width_source = vrr_trace::policy_source_e::runtime_policy;
          if (normalized_display_mode.height != resolved_optimization.display_mode->height)
            policy.height_source = vrr_trace::policy_source_e::runtime_policy;
        }
        resolved_optimization.display_mode = normalized_display_mode;
        resolved_optimization.display_mode_source = "runtime_policy";
        note_layer(resolved_optimization, "runtime_policy");
        note_reasoning(
          resolved_optimization,
          "Explicit client display mode bounds cached optimization so launch resolution stays within a sane client range."
        );
        append_normalization_reason(
          resolved_optimization,
          "Runtime policy bounded optimized display mode to the explicit client request."
        );
      }
    }

    if (doctor_v2::trials_enabled() && resolved_optimization.display_mode &&
        launch_session && !launch_session->unique_id.empty() && !_app.uuid.empty()) {
      const auto trial = doctor_trial::begin_launch(
        platf::appdata() / "doctor_trials.json",
        launch_session->unique_id,
        _app.uuid,
        launch_session->session_token,
        doctor_trial::now_epoch_seconds()
      );
      if (trial) {
        // An explicitly confirmed Doctor trial changes the stream ceiling and
        // nothing else. It never injects a game-process limiter or topology.
        resolved_optimization.display_mode->fps = trial->target_fps * 1000;
        resolved_optimization.display_mode_source = "explicit_doctor_trial";
        if (vrr_trace::enabled()) {
          launch_session->trace_display_policy.display_mode_source = vrr_trace::policy_source_e::explicit_doctor_trial;
          launch_session->trace_display_policy.target_fps_source = vrr_trace::policy_source_e::explicit_doctor_trial;
        }
        note_layer(resolved_optimization, "explicit_doctor_trial");
        note_reasoning(
          resolved_optimization,
          "An explicit one-shot Doctor trial changed only the stream FPS ceiling."
        );
        BOOST_LOG(info) << "doctor_trial: applying one-shot stream FPS ceiling "sv
                        << trial->target_fps << " for run "sv << trial->run_id;
      }
    }

    if (resolved_optimization.display_mode) {
      launch_session->width = resolved_optimization.display_mode->width;
      launch_session->height = resolved_optimization.display_mode->height;
      launch_session->fps = resolved_optimization.display_mode->fps;
      if (vrr_trace::enabled()) launch_session->trace_display_policy.resolved_fps_milli = launch_session->fps;
    }

    if (resolved_optimization.color_range) {
      config::video.color_range = *resolved_optimization.color_range;
    }

    if (resolved_optimization.hdr.has_value()) {
      launch_session->enable_hdr = *resolved_optimization.hdr;
    }

#ifdef __linux__
    const bool mirror_desktop_session = launch_session && launch_session->mirror_desktop;
    const bool gamescope_stream_session =
      config::video.linux_display.stream_mode == "gamescope_stream" ||
      config::video.linux_display.private_runtime == "gamescope";
    _session_used_gamescope_runtime = gamescope_stream_session;
    // Set true when a Steam title or Big Picture is rewired to its own
    // polaris-gamescope-session compositor.
    bool nested_wsi_session = false;
    // Private nested runtime: labwc cage and/or owned/attach gamescope.
    const bool use_cage_compositor_for_session =
      !mirror_desktop_session &&
      (config::video.linux_display.use_cage_compositor || gamescope_stream_session);
    const bool requested_headless_for_session =
      !mirror_desktop_session &&
      (config::video.linux_display.headless_mode || gamescope_stream_session);

    // #777 passes --hdr-enabled only to a +polhdr gamescope, so with any other build this
    // session's producer is SDR whatever the client asked for (#799). Settle that here, before
    // the force file, POLARIS_CLIENT_HDR, the Steam HDR variables, --hdr-enabled and the encoder
    // probe read the request, so every one of them follows the producer: capture then offers the
    // gamescope 8-bit formats, the encoder streams SDR and tells the client so, and the stream's
    // hdr_downgrade_reason names the code the pre-launch hdr_expectation gave.
    if (gamescope_stream_session && !mirror_desktop_session) {
      const auto build = platf::gamescope_build::resolve_default();
      if (!build.executable.empty() && !build.hdr_enabled(true)) {
        launch_session->pyrowave_sdr_source = pyrowave_availability::sdr_source_e::gamescope_build;
        if (launch_session->enable_hdr) {
          launch_session->enable_hdr = false;
          stream_stats::update_hdr_policy(false, "gamescope_build_not_hdr", launch_session->device_name);
          BOOST_LOG(warning) << "session_manager: HDR was requested, but the selected gamescope ["sv
                             << build.executable.string() << "] (source="sv << build.source
                             << " stamp="sv << build.stamp
                             << ") is not a Polaris HDR build and starts without --hdr-enabled; "
                                "this session streams SDR (gamescope_build_not_hdr)"sv;
        }
      }
    }

    // Portal is_hdr reads this file. Write from final enable_hdr only.
    // Never restart gamescope or rewrite from encoder probe. Session owns restart.
    {
      const char *rt = std::getenv("XDG_RUNTIME_DIR");
      if (rt && *rt) {
        const auto force_path = std::filesystem::path(rt) / "polaris-gamescope-force";
        std::ofstream out(force_path, std::ios::trunc);
        out << (launch_session->enable_hdr ? "1" : "0") << '\n';
        BOOST_LOG(info) << "portal HDR force -> "sv
                        << (launch_session->enable_hdr ? "1"sv : "0"sv)
                        << " from enable_hdr="sv
                        << (launch_session->enable_hdr ? "true"sv : "false"sv);
      }
    }

    // Nested WSI gives one compositor ownership of both the visible game and
    // its input focus. That ownership boundary is required for SDR and HDR:
    // attaching Steam and the game to the idle compositor lets Big Picture
    // remain focused while the game is also focusable. The session helper
    // supports both a per-game app id and a no-id Big Picture session.
    const auto nested_target = resolve_nested_gamescope_session_target(
      gamescope_stream_session,
      _app
    );
    if (nested_target.eligible) {
      const auto start_arg = nested_target.appid.empty() ?
        std::string {} :
        " " + nested_target.appid;
      const auto target_label = nested_target.appid.empty() ?
        "Steam Big Picture"s :
        "Steam appid=" + nested_target.appid;
      // A launcher POLARIS_GAMESCOPE_SESSION names wins, then the one beside this
      // binary over PATH, and whichever copy is used is checked against the module
      // this build ships, so a helper left by an older scripts/install run is named
      // instead of silently used.
      const auto helper = platf::gamescope_session_helper::resolve_default();
      BOOST_LOG(info) << platf::gamescope_session_helper::summary(helper);
      for (const auto &advisory : platf::gamescope_session_helper::advisories(helper)) {
        BOOST_LOG(warning) << advisory;
      }
      const boost::filesystem::path session_bin {helper.helper.string()};
      if (!session_bin.empty()) {
        nested_wsi_session = true;
        if (!nested_target.appid.empty()) {
          _app.steam_appid = nested_target.appid;
        }
        const auto start_cmd = session_bin.string() + " start" + start_arg;
        const auto wait_cmd = session_bin.string() + " wait";
        const auto stop_cmd = session_bin.string() + " stop";
        // Drop attach-era steam launches; nested session owns Steam as gamescope child.
        _app.detached.clear();
        _app.cmd = wait_cmd;
        _app.auto_detach = false;
        _app.wait_all = true;
        // Keep non-session prep (e.g. steam -shutdown undo); replace session entries.
        std::vector<proc::cmd_t> kept_prep;
        kept_prep.reserve(_app.prep_cmds.size() + 1);
        for (auto &cmd : _app.prep_cmds) {
          if (command_uses_polaris_gamescope_session(cmd.do_cmd) ||
              command_uses_polaris_gamescope_session(cmd.undo_cmd)) {
            continue;
          }
          kept_prep.push_back(std::move(cmd));
        }
        kept_prep.insert(
          kept_prep.begin(),
          proc::cmd_t {std::string {start_cmd}, std::string {stop_cmd}, false}
        );
        _app.prep_cmds = std::move(kept_prep);
        BOOST_LOG(info) << "session_manager: nested WSI "
                        << (launch_session->enable_hdr ? "HDR"sv : "SDR"sv)
                        << " path — polaris-gamescope-session start"
                        << start_arg << " (" << target_label
                        << " primary child; not attach/X11)"sv;
      }
      else {
        BOOST_LOG(warning) << "session_manager: cannot nest " << target_label
                           << " because polaris-gamescope-session is neither beside this binary nor on PATH; using attach"sv;
      }
    }
    const auto steam_guard_snapshot = snapshot_steam_big_picture_input_guard(
      use_cage_compositor_for_session,
      mirror_desktop_session,
      nested_wsi_session
    );
#endif

    if (resolved_optimization.target_bitrate_kbps.has_value()) {
      launch_session->target_bitrate_kbps = *resolved_optimization.target_bitrate_kbps;
      launch_session->target_bitrate_source = resolved_optimization.bitrate_reason.empty() ?
        resolved_optimization.bitrate_source : resolved_optimization.bitrate_reason;
    }

    if (resolved_optimization.nvenc_tune.has_value()) {
      launch_session->nvenc_tune = *resolved_optimization.nvenc_tune;
      config::video.nvenc_tune = *resolved_optimization.nvenc_tune;
    }

    auto normalized_preferred_codec = device_db::normalize_preferred_codec(
      launch_session->device_name,
      _app.name,
      resolved_optimization.preferred_codec,
      resolved_optimization.target_bitrate_kbps,
      resolved_optimization.hdr.value_or(launch_session->enable_hdr)
    );
    if (normalized_preferred_codec != resolved_optimization.preferred_codec) {
      BOOST_LOG(info) << "session_optimization: normalized preferred_codec from "sv
                      << resolved_optimization.preferred_codec.value_or("(none)"s)
                      << " to "sv
                      << normalized_preferred_codec.value_or("(client)"s)
                      << " for headless handheld UI streaming on the RAM capture path"sv;
      resolved_optimization.preferred_codec = normalized_preferred_codec;
      resolved_optimization.preferred_codec_source = "runtime_policy";
      note_layer(resolved_optimization, "runtime_policy");
      note_reasoning(
        resolved_optimization,
        "Headless labwc handheld UI sessions at modest bitrates prefer H.264 over forced HEVC"
      );
      append_normalization_reason(
        resolved_optimization,
        "Runtime policy adjusted codec selection for headless handheld UI streaming."
      );
    }

    if (resolved_optimization.preferred_codec.has_value()) {
      launch_session->preferred_codec = *resolved_optimization.preferred_codec;
    }

#ifdef __linux__
    const bool using_headless_cage_runtime =
      requested_headless_for_session &&
      use_cage_compositor_for_session;
    if (resolved_selection.pinned && virtual_display_requested_before_mode &&
        launch_session->client_named_selection.empty() &&
        session_mode != stream_display_policy::k_host_virtual_display) {
      const auto label = stream_display_policy::label_for_selection(session_mode);
      stream_stats::update_runtime_display_warning(
        "This app is set to launch as " + label + (launch_session->user_locked_virtual_display ?
          ", so this device's virtual display on every connection did not apply." :
          ", so the client's request for a virtual display did not apply."));
    }
    if (!resolved_selection.pinned && using_headless_cage_runtime && virtual_display_requested_before_mode) {
      BOOST_LOG(info) << "session_optimization: normalized virtual_display from true to false for headless cage runtime"sv;
      stream_stats::update_runtime_display_warning(
        "Virtual display request skipped: the private stream runtime provides this session's display."
      );
      resolved_optimization.virtual_display = false;
      resolved_optimization.virtual_display_source = "runtime_policy";
      note_layer(resolved_optimization, "runtime_policy");
      note_reasoning(
        resolved_optimization,
        "Headless labwc already provides the effective stream output; extra virtual display disabled."
      );
      append_normalization_reason(
        resolved_optimization,
        "Headless cage runtime owns the stream output; virtual display disabled."
      );
    }
#endif

    launch_session->optimization_source = join_layers(resolved_optimization.layers);
    if (launch_session->optimization_source.empty()) {
      launch_session->optimization_source = "default";
    }
    launch_session->optimization_reasoning = join_reasons(resolved_optimization.reasoning);
    launch_session->optimization_confidence = resolved_optimization.confidence;
    launch_session->optimization_cache_status = resolved_optimization.cache_status;
    launch_session->optimization_normalization_reason = resolved_optimization.normalization_reason;
    launch_session->optimization_recommendation_version = resolved_optimization.recommendation_version;
    const auto preferred_codec = launch_session->preferred_codec.value_or("client"s);
    const bool strict_session_encoder =
      launch_session->encoder_backend_explicit &&
      launch_session->encoder_backend != "auto";
    // Set by encoder_probe_matches_session() when the encoder passed and the HDR the launch asks for is
    // the one thing it cannot serve.
    bool session_hdr_unservable = false;
    const auto encoder_probe_matches_session = [&]() {
      session_hdr_unservable = false;
      const auto active_encoder = video::active_encoder_name();
      if (active_encoder.empty()) {
        BOOST_LOG(error) << "process: encoder probe completed without an active encoder"sv;
        return false;
      }
      if (strict_session_encoder && active_encoder != launch_session->encoder_backend) {
        BOOST_LOG(error) << "process: exact session encoder ["sv
                         << launch_session->encoder_backend
                         << "] resolved to ["sv << active_encoder
                         << "]; refusing silent fallback"sv;
        return false;
      }
      launch_session->effective_encoder_backend = active_encoder;
      const auto codec_support = video::advertised_codec_capability_state();
      launch_session->host_hdr_capable =
        codec_support.hevc_mode >= 3 || codec_support.av1_mode >= 3;
      if (launch_session->enable_hdr &&
          launch_session->host_hdr_capable == false) {
        BOOST_LOG(error) << "process: selected session encoder ["sv << active_encoder
                         << "] cannot satisfy the requested HDR stream"sv;
        session_hdr_unservable = true;
        return false;
      }
      return true;
    };
    const auto may_ignore_encoder_probe_failure = [&]() {
      return config::video.ignore_encoder_probe_failure &&
             !launch_session->encoder_backend_explicit &&
             config::video.encoder != "vulkan"sv;
    };

    BOOST_LOG(info) << "session_optimization: requested="sv
                    << launch_session->requested_width << "x"sv
                    << launch_session->requested_height << "x"sv
                    << format_session_fps(launch_session->requested_fps)
                    << " selected="sv
                    << launch_session->width << "x"sv
                    << launch_session->height << "x"sv
                    << format_session_fps(launch_session->fps)
                    << " virtual_display="sv << (launch_session->virtual_display ? "true"sv : "false"sv)
                    << " color_range="sv << config::video.color_range
                    << " max_bitrate="sv << config::video.max_bitrate
                    << " nvenc_tune="sv << config::video.nvenc_tune
                    << " preferred_codec="sv << preferred_codec
                    << " layers="sv << launch_session->optimization_source;

    uint32_t client_width = launch_session->width ? launch_session->width : 1920;
    uint32_t client_height = launch_session->height ? launch_session->height : 1080;

    uint32_t render_width = client_width;
    uint32_t render_height = client_height;

    int scale_factor = launch_session->scale_factor;
    if (_app.scale_factor != 100) {
      scale_factor = _app.scale_factor;
    }

    if (scale_factor != 100) {
      render_width *= ((float)scale_factor / 100);
      render_height *= ((float)scale_factor / 100);

      // Chop the last bit to ensure the scaled resolution is even numbered
      // Most odd resolutions won't work well
      render_width &= ~1;
      render_height &= ~1;
    }

    launch_session->width = render_width;
    launch_session->height = render_height;

    // Polaris session setup: cage-as-window architecture
    // Games render inside cage (a Wayland compositor window on DP-3).
    // No display switching, no kscreen-doctor, no HDMI-A-1.
    confighttp::set_session_state(confighttp::session_state_e::initializing);
    confighttp::emit_session_event("session_starting", "Preparing streaming session");
#ifdef __linux__
    auto session_state = session_manager::save_state();

    // Cage start is deferred — it launches with the game command below
#endif

    // Executed when returning from function
    auto fg = util::fail_guard([&]() {
      // Restore session-scoped config overrides before unwinding.
      config::video.output_name = this->initial_display;
      config::video.color_range = this->initial_color_range;
      config::video.nvenc_tune = this->initial_nvenc_tune;
      terminate_impl(false, true);
      display_device::revert_configuration();
#ifdef __linux__
      confighttp::set_session_state(confighttp::session_state_e::tearing_down);
      confighttp::emit_session_event("session_ending", "Cleaning up");
      // terminate_impl() owns exact-generation cage cleanup. Do not follow it
      // with raw PID/group signaling from stream_runtime::labwc::stop().
      session_manager::restore_state(session_state);
#endif
    });

    if (!app.gamepad.empty() && app_gamepad_override_is_supported(app.gamepad)) {
      _saved_input_config = std::make_shared<config::input_t>(config::input);
      if (app.gamepad == "disabled") {
        config::input.controller = false;
        BOOST_LOG(info) << "process: virtual gamepad disabled for app ["sv << app.name << ']';
      } else {
        config::input.controller = true;
        config::input.gamepad = app.gamepad;
        BOOST_LOG(info) << "process: virtual gamepad override for app ["sv << app.name << "] set to ["sv << app.gamepad << ']';
      }
    } else if (!app.gamepad.empty()) {
      BOOST_LOG(warning) << "process: ignoring unsupported virtual gamepad override ["sv << app.gamepad << "] for app ["sv << app.name << ']';
    }

#ifdef _WIN32
    if (
      config::video.linux_display.headless_mode        // Headless mode
      || launch_session->virtual_display // User requested virtual display
      || (!launch_session->user_locked_virtual_display && _app.virtual_display) // App default when client didn't explicitly choose
      || !video::allow_encoder_probing() // No active display presents
    ) {
      if (vDisplayDriverStatus != VDISPLAY::DRIVER_STATUS::OK) {
        // Try init driver again
        initVDisplayDriver();
      }

      if (vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
        // Try set the render adapter matching the capture adapter if user has specified one
        if (!config::video.adapter_name.empty()) {
          VDISPLAY::setRenderAdapterByName(platf::from_utf8(config::video.adapter_name));
        }

        std::string device_name;
        std::string device_uuid_str;
        uuid_util::uuid_t device_uuid;

        if (_app.use_app_identity) {
          device_name = _app.name;
          if (_app.per_client_app_identity) {
            device_uuid = uuid_util::uuid_t::parse(launch_session->unique_id);
            auto app_uuid = uuid_util::uuid_t::parse(_app.uuid);

            // Use XOR to mix the two UUIDs
            device_uuid.b64[0] ^= app_uuid.b64[0];
            device_uuid.b64[1] ^= app_uuid.b64[1];

            device_uuid_str = device_uuid.string();
          } else {
            device_uuid_str = _app.uuid;
            device_uuid = uuid_util::uuid_t::parse(_app.uuid);
          }
        } else {
          device_name = launch_session->device_name;
          device_uuid_str = launch_session->unique_id;
          device_uuid = uuid_util::uuid_t::parse(launch_session->unique_id);
        }

        memcpy(&launch_session->display_guid, &device_uuid, sizeof(GUID));

        int target_fps = launch_session->fps ? launch_session->fps : 60000;

        if (target_fps < 1000) {
          target_fps *= 1000;
        }

        if (config::video.double_refreshrate) {
          target_fps *= 2;
        }

        std::wstring vdisplayName = VDISPLAY::createVirtualDisplay(
          device_uuid_str.c_str(),
          device_name.c_str(),
          render_width,
          render_height,
          target_fps,
          launch_session->display_guid
        );

        // No matter we get the display name or not, the virtual display might still be created.
        // We need to track it properly to remove the display when the session terminates.
        launch_session->virtual_display = true;

        if (!vdisplayName.empty()) {
          BOOST_LOG(info) << "Virtual Display created at " << vdisplayName;

          // Don't change display settings when no params are given
          if (launch_session->width && launch_session->height && launch_session->fps) {
            // Apply display settings
            VDISPLAY::changeDisplaySettings(vdisplayName.c_str(), render_width, render_height, target_fps);
          }

          // Check the ISOLATED DISPLAY configuration setting and rearrange the displays
          if (config::video.isolated_virtual_display_option == true) {
            // Apply the isolated display settings
            VDISPLAY::changeDisplaySettings2(vdisplayName.c_str(), render_width, render_height, target_fps, true);
          }

          // Set virtual_display to true when everything went fine
          this->virtual_display = true;
          this->display_name = platf::to_utf8(vdisplayName);
          this->capture_generation.exact_display_name = this->display_name;

          // When using virtual display, we don't care which display user configured to use.
          // So we always set output_name to the newly created virtual display as a workaround for
          // empty name when probing graphics cards.

          config::video.output_name = display_device::map_display_name(this->display_name);
        } else {
          BOOST_LOG(warning) << "Virtual Display creation failed, or cannot get created display name in time!";
        }
      } else {
        // Driver isn't working so we don't need to track virtual display.
        launch_session->virtual_display = false;
      }
    }

    display_device::configure_display(config::video, *launch_session);

    // We should not preserve display state when using virtual display.
    // It is already handled by Windows properly.
    if (this->virtual_display) {
      display_device::reset_persistence();
    }

#elif __linux__

    // Linux virtual display creation — analogous to Windows SUDOVDA path above.
    // Resolve the display runtime once so launch, encoder probing, and UI report
    // the same effective policy.
    const auto display_policy = stream_display_policy::resolve_current(
      video::active_encoder_requires_gpu_native_capture()
    );
    // S4: labwc private runtime is derived (use_private_runtime && LABWC).
    const bool using_headless_cage =
      display_policy.requested_headless &&
      display_policy.uses_labwc();
    const bool should_use_linux_virtual_display = display_policy.use_host_virtual_display;

    if (
      !display_policy.uses_labwc() &&
      !config::video.linux_display.auto_manage_displays && (
        should_use_linux_virtual_display
      )
    ) {
      if (isLinuxVDisplayAvailable()) {
        int target_fps = launch_session->fps ? launch_session->fps : 60000;

        // Convert from milliHz to Hz if needed (Apollo uses milliHz internally).
        // Rounded: 59940 is 60 Hz, and truncating it asked a KWin screen for 59.
        if (target_fps >= 1000) {
          target_fps = (target_fps + 500) / 1000;
        }

        if (config::video.double_refreshrate) {
          target_fps *= 2;
        }

        // The screen this host adds is the device's to shape; the stream stays the device's to ask
        // for. They were the same number until now, which is why a tablet that streams 1920x1080 to
        // save bandwidth was handed a 16:9 screen to put a 16:10 desktop on, and why a host with one
        // wide monitor had no way to be given a screen shaped like the thing looking at it.
        //
        // An unusable value is ignored rather than fatal: the stream size is always an answer, and
        // refusing the launch over a display preference would be worse than the wrong shape.
        int created_width = render_width;
        int created_height = render_height;
        int created_fps = target_fps;
        if (!launch_session->virtual_display_mode.empty()) {
          const auto &mode = launch_session->virtual_display_mode;
          const auto first = mode.find('x');
          const auto second = first == std::string::npos ? std::string::npos : mode.find('x', first + 1);
          int mode_width = 0;
          int mode_height = 0;
          double mode_fps = 0.0;
          bool mode_usable = false;
          if (second != std::string::npos) {
            // parse_decimal rather than std::stod: the latter reads the process locale, so a mode
            // carrying a fractional rate would parse differently for a host started under a locale
            // whose decimal separator is a comma. A source contract forbids it for that reason.
            const auto parsed_fps = util::parse_decimal<double>(mode.substr(second + 1));
            if (parsed_fps) {
              try {
                mode_width = std::stoi(mode.substr(0, first));
                mode_height = std::stoi(mode.substr(first + 1, second - first - 1));
                mode_fps = *parsed_fps;
                mode_usable = mode_width > 0 && mode_height > 0;
              } catch (const std::exception &) {
                mode_usable = false;
              }
            }
          }
          if (mode_usable) {
            created_width = mode_width;
            created_height = mode_height;
            if (mode_fps > 0.0) {
              created_fps = static_cast<int>(mode_fps + 0.5);
              if (config::video.double_refreshrate) {
                created_fps *= 2;
              }
            }
            BOOST_LOG(info) << "Virtual display: creating "sv << created_width << 'x' << created_height
                            << '@' << created_fps << "Hz for this client; the stream stays "sv
                            << render_width << 'x' << render_height;
          } else {
            BOOST_LOG(warning) << "Virtual display: ignoring unusable client display size ["sv
                               << mode << "]; using the stream size"sv;
          }
        }

        // The scale is the other half of the size question and the one that decides whether the
        // desktop can be read. A panel's pixel count alone says nothing about how big it is.
        const double created_scale = launch_session->virtual_display_scale > 0.0 ?
                                       launch_session->virtual_display_scale :
                                       1.0;
        auto vdisplay = virtual_display::create(created_width, created_height, created_fps, created_scale);

        if (vdisplay.has_value()) {
          linux_vdisplay = std::move(vdisplay);
          // Preflight and final validation can observe a different available
          // backend than the actuator ultimately uses. Bind connector and
          // capture authority to the backend that actually created this
          // display before capture identity or game-placement hints are built.
          stream_display_policy::normalize_host_virtual_display_state_for_backend(
            linux_vdisplay->backend,
            stream_display_policy::capture_rewrite_scope_e::backend_change
          );
          this->initial_linux_display_saved = true;
          remember_host_display_default(*this);
          launch_session->virtual_display = true;
          this->virtual_display = true;
          this->display_name = linux_vdisplay->output_name;
          this->capture_generation.exact_display_name = this->display_name;

          BOOST_LOG(info) << "Virtual Display created: "sv << linux_vdisplay->output_name
                          << " ("sv << created_width << "x"sv << created_height
                          << "@"sv << created_fps << "Hz) via "sv
                          << virtual_display::backend_name(linux_vdisplay->backend);
          // A KWin virtual screen carries no HDR. Record why, so an HDR request
          // that comes out SDR has an answer in the Doctor.
          if (linux_vdisplay->backend == virtual_display::backend_e::KWIN_VIRTUAL_OUTPUT) {
            launch_session->pyrowave_sdr_source = pyrowave_availability::sdr_source_e::kwin_virtual_output;
            if (launch_session->enable_hdr) {
              stream_stats::update_hdr_policy(false, "kwin_virtual_output_sdr", launch_session->device_name);
              BOOST_LOG(info) << "Virtual Display: HDR was requested, and a KWin virtual screen carries none; streaming SDR"sv;
            }
          }

          // Set output_name to the newly created virtual display so the
          // capture pipeline uses the correct output. If platform mapping is
          // unavailable, keep the connector name rather than falling back.
          const auto mapped_output_name = display_device::map_display_name(this->display_name);
          config::video.output_name = stream_display_policy::capture_output_name_for_virtual_display(
            this->display_name,
            mapped_output_name
          );
          platf::reevaluate_capture_sources();

          if (launch_session->expected_stream_mode ==
              stream_display_policy::k_desktop_takeover) {
            auto takeover = desktop_takeover::begin(this->display_name);
            if (takeover.recovery_state && takeover.recovery_state->active) {
              linux_desktop_takeover = std::move(takeover.recovery_state);
            }
            if (!takeover) {
              const auto warning = takeover.error.empty() ?
                std::string {"Desktop Takeover could not be started safely."} :
                takeover.error;
              BOOST_LOG(error) << warning;
              stream_stats::update_runtime_display_warning(warning);
              launch_failure::refuse(503, "desktop_takeover_failed", warning, "Check the host display and the Doctor display warning, or use Mirror Desktop.");
              return 503;
            }
          }
        } else {
          BOOST_LOG(warning) << "Virtual Display creation failed on Linux"sv;
          launch_session->virtual_display = false;
          {
            auto warning = std::string {"Host Virtual Display could not be created; refusing to stream the host's current output."};
            const auto reason = virtual_display::unavailable_reason();
            if (!reason.empty()) {
              warning += " " + reason;
            }
            stream_stats::update_runtime_display_warning(warning);
            launch_failure::refuse(503, "virtual_display_failed", warning, "The Doctor display warning on the host names the reason; Private Stream needs no virtual display.");
          }
          return 503;
        }
      } else {
        BOOST_LOG(warning) << "Virtual display requested but no backend available on Linux"sv;
        launch_session->virtual_display = false;
        {
          auto warning = std::string {"Host Virtual Display is unavailable on this host; refusing to stream the host's current output."};
          const auto reason = virtual_display::unavailable_reason();
          if (!reason.empty()) {
            warning += " " + reason;
          }
          stream_stats::update_runtime_display_warning(warning);
          launch_failure::refuse(503, "virtual_display_unavailable", warning, "Load the evdi module on the host or use Private Stream, which needs no virtual display.");
        }
        return 503;
      }
    } else if (using_headless_cage) {
      BOOST_LOG(info) << "Linux virtual display: skipped because "sv
                      << display_policy.label
                      << " owns the streaming output ("sv
                      << display_policy.reason << ")"sv;
    }

    display_device::configure_display(config::video, *launch_session);

    // Reset persistence when using virtual display (same as Windows behavior)
    if (this->virtual_display) {
      display_device::reset_persistence();
    }

#else

    display_device::configure_display(config::video, *launch_session);

#endif

#ifdef __linux__
    // Enable streaming display BEFORE encoder probe so the dongle is available.
    //
    // headless_dongle has to reach prepare_for_stream() even while
    // auto_manage_displays is still false, because that path self-configures
    // through ensure_dongle_outputs_configured(): it auto-detects the connectors,
    // sets output_name, and is what turns auto_manage_displays on in the first
    // place. Gating solely on the flag made the mode unconfigurable from
    // polaris.conf, since apply_selection() is the only other place that sets it
    // and headless_dongle is refused as a per-session override. The result was a
    // session that streamed whatever the portal happened to grab, performed no
    // topology swap, and never blanked the panel the mode promises to blank,
    // without logging why.
    if (config::video.linux_display.auto_manage_displays ||
        config::video.linux_display.stream_mode == "headless_dongle") {
      int target_fps = launch_session->fps ? launch_session->fps : 60000;
      if (target_fps >= 1000) {
        target_fps /= 1000;
      }
      if (config::video.double_refreshrate) {
        target_fps *= 2;
      }
      linux_display::enable_streaming_display(render_width, render_height, target_fps);
    }

    const auto generation_id = capture_generation.generation_id;
    const auto exact_output_name = capture_generation.exact_display_name;
    const auto configured_output_name = !config::video.output_name.empty() ?
                                          config::video.output_name :
                                          config::video.linux_display.streaming_output;
    capture_generation = capture_generation::identity_t {
      .generation_id = generation_id,
      .exact_display_name = exact_output_name,
      .requested_output_name = exact_output_name.empty() ? configured_output_name : exact_output_name,
      .stream_mode = config::video.linux_display.stream_mode,
      .capture_backend = stream_display_policy::capture_for_current_mode(!exact_output_name.empty()),
      .private_runtime = config::video.linux_display.private_runtime,
      .adapter_name = config::video.adapter_name,
      .headless_mode = config::video.linux_display.headless_mode,
      .use_cage_compositor = config::video.linux_display.use_cage_compositor,
    };
    // A request no capture source can serve used to be admitted: the launch succeeded, the video
    // thread found no backend and the client saw the connection drop with a bare "-1" (#739).
    // Refuse it here with the reason instead. A viewer or input-only session captures nothing.
    if (!launch_session->input_only && !launch_session->watch_only &&
        video::refuse_launch_if_capture_unavailable(capture_generation)) {
      return 503;
    }
    // A launch that said it will ask for PyroWave is refused here, with the reason, when its capture
    // route hands over frames PyroWave cannot read. Without the word from the client the refusal
    // waits for the handshake, which can only return a status, and before either existed it came at
    // the first frame, after the client had built a decoder for a stream that carried nothing.
    if (!launch_session->input_only && !launch_session->watch_only &&
        launch_session->requested_video_codec == "pyrowave") {
      if (const auto refusal = video::pyrowave_capture_refusal(capture_generation)) {
        BOOST_LOG(error) << "Refusing launch ["sv << refusal->code << "]: "sv << launch_failure::status_message(*refusal);
        launch_failure::refuse(refusal->status, refusal->code, refusal->message, refusal->action);
        return 503;
      }
    }
#endif

    // Probe encoders again before streaming to ensure our chosen
    // encoder matches the active GPU (which could have changed
    // due to hotplugging, driver crash, primary monitor change,
    // or any number of other factors).
#ifdef __linux__
    const bool delay_encoder_probe_until_cage =
      stream_display_policy::resolve(stream_display_policy::input_t {}).should_defer_encoder_probe;
#else
    constexpr bool delay_encoder_probe_until_cage = false;
#endif
    if (!delay_encoder_probe_until_cage && no_active_sessions_at_launch) {
      const bool probe_failed = video::probe_encoders(strict_session_encoder) != 0;
      const bool matched = !probe_failed && encoder_probe_matches_session();
      switch (launch_probe_outcome(
        matched,
        !probe_failed && session_hdr_unservable,
        video::active_encoder_withholds_hdr(),
        may_ignore_encoder_probe_failure()
      )) {
        case launch_probe_outcome_e::proceed:
          break;
        case launch_probe_outcome_e::continue_despite_failure:
          BOOST_LOG(warning) << "Encoder probe failed, but continuing due to user configuration.";
          break;
        case launch_probe_outcome_e::refuse_hdr:
          video::note_launch_refused_for_hdr(strict_session_encoder);
          return 503;
        case launch_probe_outcome_e::refuse_no_encoder:
          video::note_launch_refused_by_probe(false);
          return 503;
      }
    } else if (!delay_encoder_probe_until_cage &&
               launch_session->encoder_backend_explicit &&
               !encoder_probe_matches_session()) {
      BOOST_LOG(warning) << "process: cannot change encoder selection while another stream is active"sv;
      return 409;
    }

    const auto fps_str = std::format("{:.3f}", static_cast<double>(launch_session->fps) / 1000.0);

    // Add Stream-specific environment variables
    // Polaris Compatibility (legacy Sunshine env vars)
    _env["POLARIS_APP_ID"] = _app.id;
    _env["POLARIS_APP_NAME"] = _app.name;
    _env["POLARIS_CLIENT_WIDTH"] = std::to_string(render_width);
    _env["POLARIS_CLIENT_HEIGHT"] = std::to_string(render_height);
    _env["POLARIS_CLIENT_FPS"] = config::sunshine.envvar_compatibility_mode ?
                                   std::format("{:.6f}", std::round(static_cast<double>(launch_session->fps) / 1000.0)) :
                                   fps_str;
    _env["POLARIS_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    _env["POLARIS_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    _env["POLARIS_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    _env["POLARIS_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";

    _env["POLARIS_APP_ID"] = _app.id;
    _env["POLARIS_APP_NAME"] = _app.name;
    _env["POLARIS_APP_UUID"] = _app.uuid;
    _env["POLARIS_APP_STATUS"] = "STARTING";
    _env["POLARIS_CLIENT_UUID"] = launch_session->unique_id;
    _env["POLARIS_CLIENT_NAME"] = launch_session->device_name;
    _env["POLARIS_CLIENT_WIDTH"] = std::to_string(render_width);
    _env["POLARIS_CLIENT_HEIGHT"] = std::to_string(render_height);
    _env["POLARIS_CLIENT_RENDER_WIDTH"] = std::to_string(launch_session->width);
    _env["POLARIS_CLIENT_RENDER_HEIGHT"] = std::to_string(launch_session->height);
    _env["POLARIS_CLIENT_SCALE_FACTOR"] = std::to_string(scale_factor);
    _env["POLARIS_CLIENT_FPS"] = fps_str;
    _env["POLARIS_CLIENT_HDR"] = launch_session->enable_hdr ? "true" : "false";
    _env["POLARIS_CLIENT_GCMAP"] = std::to_string(launch_session->gcmap);
    _env["POLARIS_CLIENT_HOST_AUDIO"] = launch_session->host_audio ? "true" : "false";
    _env["POLARIS_CLIENT_ENABLE_SOPS"] = launch_session->enable_sops ? "true" : "false";

    int channelCount = launch_session->surround_info & 65535;
    switch (channelCount) {
      case 2:
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "2.0";
        break;
      case 6:
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "5.1";
        break;
      case 8:
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        _env["POLARIS_CLIENT_AUDIO_CONFIGURATION"] = "7.1";
        break;
    }
    _env["POLARIS_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session->surround_params;
    _env["POLARIS_CLIENT_AUDIO_SURROUND_PARAMS"] = launch_session->surround_params;

#ifdef __linux__
    // Display-hint environment variables for game engines and runtimes.
    // These encourage games to fullscreen on the streaming display instead of the primary.
    if (!config::video.linux_display.streaming_output.empty()) {
      // Determine the streaming display's xrandr index by querying connected outputs.
      // After kscreen-doctor enables HDMI-A-1, xrandr lists it alongside DP-3.
      int display_index = 0;
      {
        FILE *pipe = popen("xrandr --query 2>/dev/null | grep ' connected' | awk '{print $1}'", "r");
        if (pipe) {
          char buf[128];
          int idx = 0;
          while (fgets(buf, sizeof(buf), pipe)) {
            std::string name(buf);
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r'))
              name.pop_back();
            if (name == config::video.linux_display.streaming_output) {
              display_index = idx;
              break;
            }
            idx++;
          }
          pclose(pipe);
        }
      }

      // SDL: which display head to fullscreen on (0-indexed)
      _env["SDL_VIDEO_FULLSCREEN_HEAD"] = std::to_string(display_index);

      // Prevent SDL games from minimizing when focus moves to the main display
      _env["SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS"] = "0";

      BOOST_LOG(info) << "Display hints: SDL_VIDEO_FULLSCREEN_HEAD="sv << display_index
                      << ", SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS=0"sv;
    }
#endif

    if (!_app.output.empty() && _app.output != "null"sv) {
#ifdef _WIN32
      // fopen() interprets the filename as an ANSI string on Windows, so we must convert it
      // to UTF-16 and use the wchar_t variants for proper Unicode log file path support.
      auto woutput = platf::from_utf8(_app.output);

      // Use _SH_DENYNO to allow us to open this log file again for writing even if it is
      // still open from a previous execution. This is required to handle the case of a
      // detached process executing again while the previous process is still running.
      _pipe.reset(_wfsopen(woutput.c_str(), L"a", _SH_DENYNO));
#else
      _pipe.reset(fopen(_app.output.c_str(), "a"));
#endif
    }

    _session_env_keys.clear();
#ifdef __linux__
    // This marker is applied only to processes launched into a Polaris-owned
    // private compositor. Never let the daemon environment or app config leak
    // it into a desktop-mirror launch.
    _env.erase("POLARIS_PRIVATE_SESSION");
    // Prep commands are child processes too. Publish the immutable session
    // credential before the nested gamescope start command executes, while
    // keeping it out of the daemon's real environment.
    set_child_only_session_env_var(
      _env,
      _session_env_keys,
      "POLARIS_SESSION_INSTANCE_ID",
      _session_instance_id
    );
    if (nested_wsi_session) {
      const auto build = platf::gamescope_build::resolve_default();
      if (build.executable.empty()) {
        return launch_failure::refuse(503, "gamescope_unavailable", "No gamescope executable is available for this session.",
                                     build.diagnostic.empty() ? "Check the Gamescope producer in Doctor." : build.diagnostic);
      }
      set_child_only_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_GAMESCOPE", build.executable.string());
      // Prep runs before the general session environment is published below.
      // Give the nested compositor the final scaled render geometry before its
      // start helper executes, without leaking it into the daemon environment.
      set_child_only_session_env_var(
        _env,
        _session_env_keys,
        "POLARIS_SESSION_TARGET_WIDTH",
        std::to_string(launch_session->width)
      );
      set_child_only_session_env_var(
        _env,
        _session_env_keys,
        "POLARIS_SESSION_TARGET_HEIGHT",
        std::to_string(launch_session->height)
      );
      set_child_only_session_env_var(
        _env,
        _session_env_keys,
        "POLARIS_SESSION_TARGET_FPS",
        format_session_fps(launch_session->fps)
      );
    }
#endif

    // Refuse a declared PyroWave HDR launch whose capture is already known to supply SDR before any
    // Do command runs. The Gamescope build and a KWin virtual output are recorded by now, and on
    // Gamescope Stream the first Do command starts Steam and the title. labwc is known only once its
    // runtime is acquired below, so the check after that acquisition stays.
    if (const int refusal = launch_session->refuse_declared_pyrowave_hdr(preset_request.hdr_requested)) {
      return refusal;
    }

    std::error_code ec;
    _app_prep_begin = std::begin(_app.prep_cmds);
    _app_prep_it = _app_prep_begin;
    prelaunch::note_stage("prep");

    for (; _app_prep_it != std::end(_app.prep_cmds); ++_app_prep_it) {
      auto &cmd = *_app_prep_it;

      // Skip empty commands
      if (cmd.do_cmd.empty()) {
        continue;
      }

#ifdef __linux__
      const bool critical_nested_session_prep =
        nested_wsi_session && command_uses_polaris_gamescope_session(cmd.do_cmd);
#else
      const bool critical_nested_session_prep = false;
#endif

      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd.do_cmd, _env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << "Executing Do Cmd: ["sv << cmd.do_cmd << "] elevated: " << cmd.elevated;
      FILE *prep_output = _pipe.get();
#ifdef __linux__
      // Session-helper diagnostics are infrastructure logs, not app output.
      // Keep them visible in the Polaris service journal even when the app has
      // no output file configured.
      if (critical_nested_session_prep) {
        prep_output = stderr;
        // Desktop Steam can appear after route admission (for example, on leaving Game Mode).
        // Reuse that policy immediately before the nested session can start Steam or a title.
        // The route froze effective app/request/device consent in this per-launch app. The
        // lifecycle lock excludes another Polaris launch; our own _app is not a desktop game.
        auto launch_policy = resolve_desktop_launch_safety_policy(
          true, false, _app.close_desktop_steam_for_private,
          _app, desktop_steam_client_active_impl(), false
        );
        if (launch_policy.recommendedAction == "force_private_stream_after_desktop_steam_shutdown") {
          if (!request_desktop_steam_shutdown_for_private_stream()) {
            return launch_failure::refuse(409, "desktop_steam_shutdown_failed",
              "Desktop Steam did not finish shutting down on the host.",
              "Quit Steam on the host, then launch again.");
          }
          launch_policy = resolve_desktop_launch_safety_policy_after_shutdown(_app, false);
        }
        if (launch_policy.recommendedAction == "refuse_private_stream") {
          return launch_failure::refuse(409, "desktop_active_private_stream_refused",
            "Unsafe private stream launch refused because desktop Steam is active.",
            "Quit Steam on the host, or turn on \"Close Steam on the host to start games\" for this device in Devices so Polaris closes Steam for you, or retry with explicit desktop mirroring.");
        }
      }
#endif
      auto child = platf::run_command(
        cmd.elevated,
        true,
        cmd.do_cmd,
        working_dir,
        _env,
        prep_output,
        ec,
        nullptr
      );

      if (ec) {
        BOOST_LOG(warning) << "Couldn't run ["sv << cmd.do_cmd << "]: System: "sv << ec.message();
        confighttp::emit_session_event("warning", "Prep command failed: " + cmd.do_cmd);
        if (critical_nested_session_prep) {
          BOOST_LOG(error) << "session_manager: critical nested gamescope prep command failed to execute"sv;
          confighttp::emit_session_event("error", "Nested gamescope session failed to start");
          return launch_failure::refuse(503, "gamescope_session_failed", "The nested gamescope session did not start.", "Check that gamescope is installed on the host; the host journal has its own error, and the Doctor has a Gamescope helper report.");
        }
        // Non-fatal: continue session even if ordinary prep-cmd fails
        continue;
      }

      const auto prep_timeout = critical_nested_session_prep ?
        nested_gamescope_start_timeout :
        _app.exit_timeout;
      if (critical_nested_session_prep) {
        BOOST_LOG(info) << "session_manager: waiting up to "sv
                        << prep_timeout.count() << "s for nested gamescope startup"sv;
      }
      const bool prep_timed_out = wait_for_configured_command(child, cmd.do_cmd, prep_timeout);
      if (prep_timed_out && critical_nested_session_prep) {
        // The command may have published durable recovery state before timing
        // out. Mark its undo as eligible so terminate_impl drives stop.
        ++_app_prep_it;
        BOOST_LOG(error) << "session_manager: nested gamescope startup timed out after "sv
                         << prep_timeout.count() << "s"sv;
        confighttp::emit_session_event(
          "warning",
          "Nested gamescope startup timed out after " + std::to_string(prep_timeout.count()) + "s"
        );
        confighttp::emit_session_event("error", "Nested gamescope session failed to start");
        return launch_failure::refuse(503, "gamescope_session_failed", "The nested gamescope session did not start in time.", "Check that gamescope is installed on the host; the host journal has its own error, and the Doctor has a Gamescope helper report.");
      }
      auto ret = child.exit_code();
      if (ret != 0) {
        BOOST_LOG(warning) << '[' << cmd.do_cmd << "] returned code ["sv << ret << ']';
        confighttp::emit_session_event("warning", "Prep command returned " + std::to_string(ret));
        if (critical_nested_session_prep) {
          // The command may have published durable recovery state before failing.
          // Mark its undo as eligible so terminate_impl can drive credentialed stop.
          ++_app_prep_it;
          BOOST_LOG(error) << "session_manager: critical nested gamescope prep command failed"sv;
          confighttp::emit_session_event("error", "Nested gamescope session failed to start");
          return launch_failure::refuse(503, "gamescope_session_failed", "The nested gamescope session did not start.", "Check that gamescope is installed on the host; the host journal has its own error, and the Doctor has a Gamescope helper report.");
        }
        // Non-fatal: continue session for ordinary prep commands. Continuing is
        // the right call and also the reason this needs recording: nothing
        // downstream will mention that a setup step the app depends on did not
        // succeed, so the session looks healthy while being half-prepared.
        verified_action::confirm(
          "process.prep_command",
          "Run the app's prep commands before launching it",
          "exit 0",
          "exit " + std::to_string(ret)
        );
      }
    }

    _env["POLARIS_APP_STATUS"] = "RUNNING";

#ifdef __linux__
    // The plugin applies to this launch only. Existing per-game and host environment
    // choices take precedence. The compositor sees the same value as the game.
    if (can_use_mangohud_tool(_app) && std::getenv("MANGOHUD") == nullptr &&
        _env.find("MANGOHUD") == _env.end() && library_catalog::host()->snapshot()->requests_mangohud(_app.uuid)) {
      _app.env_vars.emplace("MANGOHUD", "1");
      _session_env_keys.insert("MANGOHUD");
    }
#endif

    // Apply per-app environment variables (e.g., MANGOHUD=1, PROTON_NO_FSYNC=1)
    // Set on both boost _env (for non-cage launches) and real environ (for fork/exec in cage)
    for (const auto &[key, val] : _app.env_vars) {
      if (is_reserved_session_env_key(key)) {
        BOOST_LOG(warning) << "Ignoring reserved per-app environment key: " << key;
        continue;
      }
      _env[key] = val;
      platf::set_env(key, val);
      BOOST_LOG(info) << "Per-app env: " << key << "=" << val;
    }

#ifdef __linux__
    // Generic app environment is untrusted configuration. Reassert the exact
    // generated credential child-only after overlay application and ensure no
    // value remains in the daemon environment for later sessions to inherit.
    platf::unset_env("POLARIS_SESSION_INSTANCE_ID");
    set_child_only_session_env_var(
      _env,
      _session_env_keys,
      "POLARIS_SESSION_INSTANCE_ID",
      _session_instance_id
    );
    _audio_context = {};
    if (config::audio.stream) {
      _audio_context = audio::get_audio_ctx_ref();
      if (_audio_context) {
        const auto session_audio_channels = normalized_audio_channel_count(channelCount);
        const auto sink = audio::select_sink_name(*_audio_context.get(), session_audio_channels, launch_session->host_audio);
        if (audio::should_route_session_sink_without_default(*_audio_context.get(), sink, launch_session->host_audio)) {
          set_session_env_var(_env, _session_env_keys, "PULSE_SINK", sink);
          set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_AUDIO_SINK", sink);
          BOOST_LOG(info) << "Linux audio isolation: routing launched apps to virtual sink ["sv
                          << sink << "] without changing the user's default sink"sv;
        }
      } else {
        BOOST_LOG(warning) << "Linux audio isolation: audio control unavailable; launched apps will use the current default sink"sv;
      }
    }
#endif

    set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_REQUESTED_FPS", format_session_fps(launch_session->requested_fps));
    set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_TARGET_FPS", format_session_fps(launch_session->fps));
    set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_OPTIMIZATION_SOURCE", launch_session->optimization_source);

    // The stream target is encoder/session policy only. Polaris never injects
    // MangoHud, DXVK, or VKD3D limiters into the launched game process.
    launch_session->pacing_policy = "stream_fps_only";
    set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_PACING_POLICY", launch_session->pacing_policy);
    const int stream_target_fps = launch_session->fps >= 1000 ?
      static_cast<int>(std::round(static_cast<double>(launch_session->fps) / 1000.0)) :
      launch_session->fps;
#ifdef __linux__
    // User-authored MangoHud configuration remains supported where the private
    // runtime can safely carry it. This gate never creates or edits a limiter.
    const bool allow_cage_mangohud = cage_mangohud_allowed_for_session(
      _app,
      config::video.linux_display.use_cage_compositor,
      config::video.linux_display.headless_mode
    );
#endif

    if (launch_session->target_bitrate_kbps) {
      set_session_env_var(_env, _session_env_keys, "POLARIS_SESSION_TARGET_BITRATE_KBPS",
                          std::to_string(*launch_session->target_bitrate_kbps));
    }

#ifdef __linux__
    bool cage_started_with_detached_client = false;

    auto reprobe_encoders_for_cage = [&](bool strict_configured_encoder = false, bool save_successful_cache = true) -> bool {
      const bool encoder_selected = !video::active_encoder_name().empty();
      if (!should_reprobe_deferred_cage_encoder(
            config::video.linux_display.use_cage_compositor,
            no_active_sessions_at_launch,
            encoder_selected
          )) {
        return true;
      }

      if (!no_active_sessions_at_launch && !encoder_selected) {
        BOOST_LOG(warning) << "session_manager: No encoder is selected after a deferred cage probe; "sv
                           << "reprobing despite an already-counted session"sv;
      }

      const auto cage_socket = stream_runtime::labwc::wayland_socket();
      if (cage_socket.empty()) {
        BOOST_LOG(error) << "session_manager: Cage compositor started without an active WAYLAND_DISPLAY socket for encoder reprobe"sv;
        if (config::video.ignore_encoder_probe_failure &&
            !launch_session->encoder_backend_explicit &&
            config::video.encoder != "vulkan"sv) {
          BOOST_LOG(warning) << "Encoder probe failed, but continuing due to user configuration."sv;
          return true;
        }
        launch_failure::refuse(
          503,
          "private_runtime_socket_missing",
          "The private stream compositor started without a Wayland socket, so no encoder could be probed against it.",
          "Restart Polaris on the host and launch again; if it repeats, the host journal has the compositor error."
        );
        return false;
      }

      BOOST_LOG(info) << "session_manager: Reprobing encoders against cage socket ["sv << cage_socket << ']';
      const auto original_wayland_display = copy_env_var("WAYLAND_DISPLAY");
      const auto original_at_spi_bus_address = copy_env_var("AT_SPI_BUS_ADDRESS");

      platf::set_env("WAYLAND_DISPLAY", cage_socket);
      platf::set_env("AT_SPI_BUS_ADDRESS", "");

      const int probe_status = video::probe_encoders(strict_configured_encoder, save_successful_cache);

      restore_env_var("AT_SPI_BUS_ADDRESS", original_at_spi_bus_address);
      restore_env_var("WAYLAND_DISPLAY", original_wayland_display);

      const bool matched = probe_status == 0 && encoder_probe_matches_session();
      switch (launch_probe_outcome(
        matched,
        probe_status == 0 && session_hdr_unservable,
        video::active_encoder_withholds_hdr(),
        may_ignore_encoder_probe_failure()
      )) {
        case launch_probe_outcome_e::proceed:
          BOOST_LOG(info) << "session_manager: Cage reprobe selected encoder ["
                          << video::active_encoder_name() << ']';
          return true;
        case launch_probe_outcome_e::continue_despite_failure:
          BOOST_LOG(warning) << "Encoder probe failed, but continuing due to user configuration."sv;
          return true;
        case launch_probe_outcome_e::refuse_hdr:
          video::note_launch_refused_for_hdr(strict_session_encoder);
          return false;
        case launch_probe_outcome_e::refuse_no_encoder:
          break;
      }
      video::note_launch_refused_by_probe(true);
      return false;
    };

    const bool requested_headless = requested_headless_for_session;
    const bool prefer_gpu_native_capture = config::video.linux_display.prefer_gpu_native_capture;
    const bool encoder_requires_gpu_native_capture = video::active_encoder_requires_gpu_native_capture();
    const bool automatic_encoder_prefers_gpu_native_capture =
      video::automatic_encoder_prefers_gpu_native_capture();
    const bool should_try_gpu_native_cage_probe =
      prefer_gpu_native_capture ||
      encoder_requires_gpu_native_capture ||
      automatic_encoder_prefers_gpu_native_capture;
    const bool should_probe_windowed_cage_for_gpu_native =
      use_cage_compositor_for_session &&
      !gamescope_stream_session &&
      stream_runtime::labwc::should_attempt_windowed_gpu_native_probe(
        requested_headless,
        prefer_gpu_native_capture || automatic_encoder_prefers_gpu_native_capture,
        should_try_gpu_native_cage_probe
      );
    stream_stats::reset_gpu_native_probe(should_probe_windowed_cage_for_gpu_native, no_active_sessions_at_launch);
    const auto cached_windowed_gpu_native_probe_result =
      should_probe_windowed_cage_for_gpu_native ?
        stream_runtime::labwc::cached_windowed_gpu_native_probe_result() :
        std::optional<bool> {};
    const auto cached_headless_extcopy_dmabuf_probe_result =
      should_probe_windowed_cage_for_gpu_native ?
        stream_runtime::labwc::cached_headless_extcopy_dmabuf_probe_result() :
        std::optional<bool> {};
    bool force_windowed_cage_for_gpu_native = false;
    bool headless_extcopy_dmabuf_selected = false;
    const int cage_refresh_hz = std::max(stream_target_fps, 1);

    const int gpu_native_probe_fps = std::max(stream_target_fps, 1);
    const video::config_t gpu_native_probe_config {
      static_cast<int>(render_width),
      static_cast<int>(render_height),
      gpu_native_probe_fps,
      1000,
      1,
      0,
      1,
      0,
      0,
      0,
      0,
      gpu_native_probe_fps,
      false,
    };

    // Stream path policy (labwc / portal / host / gamescope).
    const auto path_policy = stream_display_policy::resolve_current(
      encoder_requires_gpu_native_capture,
      false
    );
    // Nested WSI owns gamescope-0 (Steam as primary child). Do not attach/spawn a
    // second idle compositor; that loses the game surface and input-focus boundary.
    const bool need_private_runtime =
      use_cage_compositor_for_session && !nested_wsi_session;
    const bool prefer_gamescope =
      path_policy.runtime == stream_path::runtime_kind_e::GAMESCOPE ||
      gamescope_stream_session;
    auto *private_runtime = need_private_runtime ?
      stream_runtime::acquire(
        prefer_gamescope ? stream_path::runtime_kind_e::GAMESCOPE : stream_path::runtime_kind_e::LABWC
      ) :
      nullptr;
    if (need_private_runtime && !private_runtime) {
      BOOST_LOG(error) << "session_manager: Private stream runtime is not available for path ["sv
                       << path_policy.selection << "] backend=["sv << path_policy.backend_name << ']';
      return launch_failure::refuse(503, "private_runtime_unavailable", "The private stream runtime (" + std::string {path_policy.backend_name} + ") is not available on this host for " + std::string {path_policy.selection} + ".", "Install labwc on the host, or gamescope for Gamescope Stream, or use Mirror Desktop.");
    }
    if (private_runtime && private_runtime->backend_id() == stream_display_policy::k_runtime_labwc) {
      launch_session->pyrowave_sdr_source = pyrowave_availability::sdr_source_e::private_labwc;
    }
    // An encoder preset may already have selected SDR. The caller still needs the
    // capture reason for its explicitly requested PyroWave HDR format.
    if (const int refusal = launch_session->refuse_declared_pyrowave_hdr(preset_request.hdr_requested)) {
      return refusal;
    }
    if (_epic_private_requested && (session_mode != stream_display_policy::k_headless_stream ||
        mirror_desktop_session || !use_cage_compositor_for_session || !requested_headless_for_session ||
        nested_wsi_session || gamescope_stream_session || !private_runtime ||
        private_runtime->backend_id() != stream_display_policy::k_runtime_labwc)) {
      return launch_failure::refuse(409, "epic_private_runtime_required", "Epic Private Stream requires this launch's actual labwc private runtime.",
        "Select labwc for Private Stream, or explicitly choose Mirror Desktop. Epic was not launched on the desktop.");
    }

    auto log_runtime_state = [&]() {
      platf::runtime_state_t runtime_state;
      if (private_runtime) {
        runtime_state = private_runtime->runtime_state();
      }
      else {
        runtime_state.backend_name = path_policy.backend_name.empty() ? "host" : path_policy.backend_name;
        runtime_state.path_id = path_policy.selection;
        runtime_state.requested_headless = path_policy.requested_headless;
        runtime_state.effective_headless = path_policy.effective_headless;
        runtime_state.gpu_native_override_active = false;
      }
      if (runtime_state.path_id.empty()) {
        runtime_state.path_id = path_policy.selection;
      }
      stream_stats::update_runtime_state(runtime_state);
      BOOST_LOG(info) << "session_runtime: path="sv << runtime_state.path_id
                      << " backend="sv << runtime_state.backend_name
                      << " requested_headless="sv << runtime_state.requested_headless
                      << " effective_headless="sv << runtime_state.effective_headless
                      << " gpu_native_override_active="sv << runtime_state.gpu_native_override_active;
    };
    // Always publish an honest backend for non-labwc (portal/gamescope/host) sessions.
    if (!use_cage_compositor_for_session) {
      log_runtime_state();
    }

    auto start_cage_session = [&](const std::string &startup_cmd, bool force_windowed, bool strict_configured_encoder = false, bool save_successful_cache = true, bool probe_only = false) -> bool {
      if (!private_runtime) {
        return false;
      }
      if (private_runtime->is_running()) {
        private_runtime->stop();
      }

      const stream_runtime::start_params_t start_params {
        .width = static_cast<int>(render_width),
        .height = static_cast<int>(render_height),
        .refresh_hz = cage_refresh_hz,
        .game_cmd = startup_cmd,
        .force_windowed = force_windowed,
        .allow_mangohud = allow_cage_mangohud,
        .session_instance_id = _session_instance_id,
        .requested_refresh_hz = launch_session->requested_fps,
        .hdr_requested = launch_session->enable_hdr,
        // Only a Steam launch gets an owned gamescope's --steam focus policy (#800).
        .steam_integration = context_uses_steam(_app),
      };
      if (!private_runtime->start(start_params)) {
        return false;
      }

      if (private_runtime->backend_id() == stream_display_policy::k_runtime_labwc) {
        capture_generation.private_wayland_socket = private_runtime->wayland_socket();
        capture_generation.private_runtime_instance_id = _session_instance_id;
        if (capture_generation.private_wayland_socket.empty() ||
            stream_runtime::labwc::session_instance_id() != _session_instance_id) {
          BOOST_LOG(error) << "session_manager: Private labwc generation identity was not published exactly"sv;
          private_runtime->stop();
          return false;
        }
      } else {
        capture_generation.private_wayland_socket.clear();
        capture_generation.private_runtime_instance_id.clear();
      }

      if (!reprobe_encoders_for_cage(strict_configured_encoder, save_successful_cache)) {
        private_runtime->stop();
        return false;
      }
      if (!probe_only && video::refuse_launch_if_capture_unavailable(capture_generation)) {
        private_runtime->stop();
        return false;
      }

      log_runtime_state();
      const auto runtime_state = private_runtime->runtime_state();
      if (!probe_only) {
        // Startup and capture/encoder admission have succeeded. Freeze the real
        // route before RTSP publication; temporary probes must not decide it.
        launch_session->input_capabilities.bind_effective_runtime(
          runtime_state.backend_name, runtime_state.effective_headless);
      }
      if (!runtime_state.effective_headless && !probe_only) {
        // KDE edit mode only matters when the private compositor is a visible
        // nested window. A probe cage is torn down immediately, and the probe's
        // own guard stops the cage but not this watchdog, which would then poll
        // D-Bus at 2Hz for the rest of the session for nothing.
        session_manager::start_edit_mode_watchdog();
      }
      return true;
    };

    auto probe_headless_extcopy_dmabuf_cage = [&]() -> bool {
      if (!should_probe_windowed_cage_for_gpu_native || !no_active_sessions_at_launch) {
        return false;
      }

      auto encoder_name = video::active_encoder_name();
      auto encoder_label = encoder_name.empty() ? "unknown" : encoder_name;
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "running");
      BOOST_LOG(info) << "session_manager: Probing headless_extcopy_dmabuf with encoder ["
                      << encoder_label << ']';

      auto stop_probe_cage = util::fail_guard([&]() {
        if (stream_runtime::labwc::is_running()) {
          stream_runtime::labwc::stop();
        }
      });

      if (!start_cage_session("", false, true, false, true)) {
        stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "compositor_encoder_init", "compositor_or_encoder_init_failed");
        BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe could not initialize the compositor/encoder path"sv;
        return false;
      }

      const auto runtime_state = stream_runtime::labwc::runtime_state();
      if (!runtime_state.effective_headless) {
        stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "runtime_validation", "not_effective_headless");
        BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe did not start an effective headless runtime"sv;
        return false;
      }

      if (!video::active_encoder_runtime_supports_config(gpu_native_probe_config)) {
        stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "ineligible", "encoder_validation", "encoder_config_not_supported");
        BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe did not validate the active encoder configuration"sv;
        return false;
      }

      const bool extcopy_initialized =
        stream_runtime::labwc::cached_headless_extcopy_dmabuf_probe_result() == std::optional<bool> {true};
      const bool live_gpu_frame_converted =
        extcopy_initialized && video::active_encoder_runtime_supports_live_gpu_capture(gpu_native_probe_config);

      if (!stream_runtime::labwc::headless_extcopy_dmabuf_probe_succeeded(extcopy_initialized, live_gpu_frame_converted)) {
        stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
        if (!extcopy_initialized) {
          const auto current_stats = stream_stats::get_current();
          const auto &headless_attempt = current_stats.gpu_native_probe.headless_extcopy;
          if (!headless_attempt.failure_reason.empty()) {
            BOOST_LOG(info) << "session_manager: Retaining headless extcopy failure reason ["
                            << headless_attempt.failure_reason << "] from capture initialization";
          } else {
            const auto gpu_profile = stream_stats::linux_gpu_profile_json(current_stats);
            if (gpu_profile.value("adapter_pairing_status", std::string {}) == "mismatched") {
              stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "device_pairing", "cross_gpu_adapter_mismatch");
            } else {
              stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "capture_init", "dmabuf_capture_not_initialized");
            }
          }
          BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe did not initialize DMA-BUF capture"sv;
        } else {
          stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "frame_conversion", "live_gpu_frame_conversion_failed");
          BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe did not validate live GPU frame conversion"sv;
        }
        return false;
      }

      stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(true);
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "succeeded");
      BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf probe succeeded with encoder ["
                      << video::active_encoder_name() << ']';
      return true;
    };

    auto probe_windowed_gpu_native_cage = [&]() -> bool {
      if (!should_probe_windowed_cage_for_gpu_native || !no_active_sessions_at_launch) {
        return false;
      }

      auto encoder_name = video::active_encoder_name();
      auto encoder_label = encoder_name.empty() ? "unknown" : encoder_name;
      stream_stats::update_gpu_native_probe_attempt("windowed", "running");
      BOOST_LOG(info) << "session_manager: Probing windowed labwc for GPU-native capture with encoder ["
                      << encoder_label << ']';

      auto stop_probe_cage = util::fail_guard([&]() {
        if (stream_runtime::labwc::is_running()) {
          stream_runtime::labwc::stop();
        }
      });

      if (!start_cage_session("", true, true, false, true)) {
        stream_runtime::labwc::update_windowed_gpu_native_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("windowed", "failed", "compositor_encoder_init", "compositor_or_encoder_init_failed");
        BOOST_LOG(info) << "session_manager: Windowed GPU-native cage probe could not initialize the compositor/encoder path; staying headless"sv;
        return false;
      }

      if (!video::active_encoder_runtime_supports_live_gpu_capture(gpu_native_probe_config)) {
        stream_runtime::labwc::update_windowed_gpu_native_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("windowed", "failed", "first_frame", "no_live_dmabuf_frame");
        BOOST_LOG(info) << "session_manager: Windowed GPU-native cage probe did not deliver a live DMA-BUF frame; staying headless"sv;
        return false;
      }

      stream_runtime::labwc::update_windowed_gpu_native_probe_result(true);
      stream_stats::update_gpu_native_probe_attempt("windowed", "succeeded");
      BOOST_LOG(info) << "session_manager: Windowed GPU-native cage probe succeeded with encoder ["
                      << video::active_encoder_name() << ']';
      return true;
    };

    auto resolve_windowed_gpu_native_fallback = [&]() -> bool {
      // The override trades true headless away to keep GPU-native capture, so
      // it is worth nothing to an encoder Polaris will not import GPU frames
      // from: the session would give up headless and then fall back to RAM
      // anyway. Probing it is worse than pointless — the probe drives the same
      // conversion path that crashes these stacks, in this process.
      //
      // An unresolved encoder reports `unknown` rather than a safe answer, and
      // refusing on that would take the override away from stacks that are
      // fine, so only a known-unsafe type is refused here. The capture-time
      // gate covers the rest, by which point the encoder is always chosen.
      const auto encoder_mem_type = video::active_encoder_mem_type();
      if (encoder_mem_type != platf::mem_type_e::unknown &&
          !stream_runtime::labwc::gpu_native_dmabuf_is_safe(
            encoder_mem_type,
            wlgrab_capture_policy::gpu_native_capture_route_e::windowed_nested,
            std::nullopt
          )) {
        stream_stats::update_gpu_native_probe_attempt("windowed", "ineligible", "policy", "vaapi_gpu_native_dmabuf_disabled_for_stability");
        BOOST_LOG(info) << "session_manager: Skipping the windowed GPU-native fallback for encoder ["
                        << (video::active_encoder_name().empty() ? "unknown" : video::active_encoder_name())
                        << "] because its GPU-native DMA-BUF path is disabled for stability; staying headless"sv;
        return false;
      }

      if (cached_windowed_gpu_native_probe_result == std::optional<bool> {true}) {
        stream_stats::update_gpu_native_probe_attempt("windowed", "succeeded", {}, {}, true);
        BOOST_LOG(info) << "session_manager: Reusing cached windowed_dmabuf_override probe result"sv;
        return true;
      }

      if (cached_windowed_gpu_native_probe_result == std::optional<bool> {false}) {
        stream_stats::update_gpu_native_probe_attempt("windowed", "ineligible", "cache", "cached_unsupported", true);
        BOOST_LOG(info) << "session_manager: Cached windowed_dmabuf_override probe result indicates nested DMA-BUF capture is unavailable on this runtime"sv;
        return false;
      }

      return probe_windowed_gpu_native_cage();
    };

    if (cached_headless_extcopy_dmabuf_probe_result == std::optional<bool> {true}) {
      headless_extcopy_dmabuf_selected = true;
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "succeeded", {}, {}, true);
      BOOST_LOG(info) << "session_manager: Reusing cached headless_extcopy_dmabuf probe result; keeping true headless runtime"sv;
    } else if (cached_headless_extcopy_dmabuf_probe_result == std::optional<bool> {false}) {
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "ineligible", "cache", "cached_unsupported", true);
      BOOST_LOG(info) << "session_manager: Cached headless_extcopy_dmabuf probe result indicates headless DMA-BUF capture is unavailable; evaluating windowed fallback"sv;
      force_windowed_cage_for_gpu_native = resolve_windowed_gpu_native_fallback();
    } else if (probe_headless_extcopy_dmabuf_cage()) {
      headless_extcopy_dmabuf_selected = true;
      BOOST_LOG(info) << "session_manager: headless_extcopy_dmabuf selected; keeping true headless runtime"sv;
    } else if (should_probe_windowed_cage_for_gpu_native) {
      BOOST_LOG(info) << "session_manager: headless_shm_fallback would be used for true headless; evaluating windowed GPU-native fallback"sv;
      force_windowed_cage_for_gpu_native = resolve_windowed_gpu_native_fallback();
    }

    if (headless_extcopy_dmabuf_selected) {
      stream_stats::update_gpu_native_probe_selection("headless_extcopy_dmabuf");
    } else if (force_windowed_cage_for_gpu_native) {
      stream_stats::update_gpu_native_probe_selection("windowed_dmabuf_override");
    } else if (should_probe_windowed_cage_for_gpu_native) {
      stream_stats::update_gpu_native_probe_selection("headless_shm", "headless_shm");
    }

    auto encoder_name = video::active_encoder_name();
    auto encoder_label = encoder_name.empty() ? "unknown" : encoder_name;
    if (force_windowed_cage_for_gpu_native) {
      BOOST_LOG(warning) << "session_manager: windowed_dmabuf_override selected because headless_extcopy_dmabuf was unavailable and encoder ["
                         << encoder_label
                         << "] can use a GPU-native capture path"sv;
    }

    const bool has_launch_commands = !_app.detached.empty() || !_app.cmd.empty();
    platf::gamepad::isolation::strict_gamepad_isolation_plan_t gamepad_isolation_plan;
    bool gamepad_isolation_prepared = false;

    auto should_apply_headless_gamepad_isolation = [&]() {
      return has_launch_commands &&
             use_cage_compositor_for_session &&
             requested_headless_for_session &&
             !force_windowed_cage_for_gpu_native;
    };

    auto prepare_headless_gamepad_isolation = [&]() {
      if (gamepad_isolation_prepared || !should_apply_headless_gamepad_isolation()) {
        return;
      }
      gamepad_isolation_prepared = true;
      gamepad_isolation_plan = platf::gamepad::isolation::prepare_headless_labwc_launch();
      auto stats = stream_stats::get_current();
      std::string isolation_mode = "unknown";
      switch (gamepad_isolation_plan.mode) {
        case platf::gamepad::isolation::isolation_mode_e::disabled:
          isolation_mode = "disabled";
          break;
        case platf::gamepad::isolation::isolation_mode_e::strict_bwrap:
          isolation_mode = "strict_bwrap";
          break;
        case platf::gamepad::isolation::isolation_mode_e::best_effort_sdl:
          isolation_mode = "best_effort_sdl";
          break;
        case platf::gamepad::isolation::isolation_mode_e::unavailable:
          isolation_mode = "unavailable";
          break;
      }
      stream_stats::update_controller_input_state(
        stats.input_virtual_controller_created,
        stats.input_virtual_controller_number,
        stats.input_virtual_controller_kind,
        stats.input_virtual_controller_error,
        isolation_mode,
        gamepad_isolation_plan.reason,
        stats.input_haptics_supported,
        stats.input_haptics_detail
      );

      if (gamepad_isolation_plan.strict_applied() && context_uses_steam(_app)) {
        const auto steam_input = game_library::steam_input_snapshot();
        stream_stats::update_steam_input_state(
          steam_input.status,
          steam_input.profiles_checked,
          steam_input.profiles_with_xbox_support,
          steam_input.forced_app_count,
          steam_input.detail
        );
      } else {
        stream_stats::update_steam_input_state(
          "not_applicable",
          0,
          0,
          0,
          gamepad_isolation_plan.strict_applied() ?
            "The active launch does not use Steam." :
            "Strict gamepad isolation is not active."
        );
      }
    };

    auto apply_gamepad_sdl_env = [&](auto &env) {
      prepare_headless_gamepad_isolation();
      if (!gamepad_isolation_plan.fallback_applied()) {
        return;
      }
      for (const auto &[key, value] : gamepad_isolation_plan.fallback_sdl.env) {
        env[key] = value;
      }
    };

    auto command_with_gamepad_isolation = [&](const std::string &command) {
      prepare_headless_gamepad_isolation();
      return platf::gamepad::isolation::command_with_headless_gamepad_isolation(command, gamepad_isolation_plan);
    };
    auto start_cage_with_runtime_fallback = [&](const std::string &startup_cmd) -> bool {
      confighttp::set_session_state(confighttp::session_state_e::cage_starting);
      confighttp::emit_session_event("cage_starting", "Starting compositor");

      if (force_windowed_cage_for_gpu_native &&
          start_cage_session(startup_cmd, true, strict_session_encoder)) {
        return true;
      }

      if (force_windowed_cage_for_gpu_native) {
        stream_runtime::labwc::update_windowed_gpu_native_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("windowed", "failed", "session_start", "windowed_override_start_failed");
        stream_stats::update_gpu_native_probe_selection("headless_shm", "headless_shm");
        BOOST_LOG(warning) << "session_manager: windowed_dmabuf_override start failed; falling back to headless_shm_fallback if headless DMA-BUF remains unavailable"sv;
        force_windowed_cage_for_gpu_native = false;
      }

      return start_cage_session(
        command_with_gamepad_isolation(startup_cmd),
        false,
        strict_session_encoder
      );
    };

    auto stop_guard_on_failed_launch = util::fail_guard([this]() {
      stop_steam_big_picture_input_guard();
    });
    start_steam_big_picture_input_guard(_env, steam_guard_snapshot);

    if (has_launch_commands) {
      _retained_gamepad = input::preallocate_gamepad(
        launch_session ? launch_session->controller_type : 0,
        // A failed windowed probe may still fall back to an isolated headless
        // launch, so retain the pad before either runtime is started.
        use_cage_compositor_for_session && requested_headless_for_session && launch_session ?
          launch_session->unique_id : std::string {});
    }

    // Start private runtime, then launch detached app commands into it.
    // Labwc: first detached is the kiosk primary client.
    // Gamescope (SB-5): attach/owned start ignores primary game_cmd when idle
    // gamescope-0 is already present — launch all detached via sanitize + process env
    // (no shell wrap_cmd dual path; mode-neutral steam-appid imports).
    const bool gamescope_private_runtime =
      private_runtime &&
      private_runtime->backend_id() == stream_display_policy::k_runtime_gamescope;

    // Issue #234: the Flatpak portal builds each sandbox from its own service
    // environment, so it overwrites DISPLAY with the login session's and binds
    // only that X socket. Nothing Polaris exports survives the hop, so the most
    // useful thing it can do is name the hazard at launch instead of leaving a
    // black stream behind.
    auto warn_on_portal_display_hop = [](const std::string &cmd) {
      if (!private_session_attach::may_lose_display_to_flatpak_portal(cmd)) {
        return;
      }
      BOOST_LOG(warning) << "private_session: ["sv << cmd
                         << "] launches through Flatpak. The Flatpak portal replaces DISPLAY with the "sv
                         << "host session's and binds only that X socket, so X11 clients such as Proton "sv
                         << "and Wine can render to the host desktop instead of the private session "sv
                         << "(issue #234). A native, non-Flatpak launcher avoids the hop. See "sv
                         << "docs/troubleshooting.md."sv;
      warn_if_flatpak_app_already_running(cmd);
    };

    auto spawn_detached_into_runtime = [&](const std::string &raw_cmd) {
      const auto cmd = session_launch_linux::sanitize_cage_command(raw_cmd);
      auto cmd_env = _env;
      if (!allow_cage_mangohud) {
        strip_mangohud_env(cmd_env);
      }
      apply_gamepad_sdl_env(cmd_env);
      if (gamescope_private_runtime) {
        if (!session_launch_linux::apply_gamescope_attach_env(cmd_env, private_runtime, launch_session->enable_hdr)) {
          return false;
        }
      }
      else {
        session_launch_linux::apply_labwc_child_env(cmd_env, private_runtime);
        warn_on_portal_display_hop(raw_cmd);
      }
      const auto launch_cmd = command_with_gamepad_isolation(cmd);
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(raw_cmd, cmd_env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << (gamescope_private_runtime ? "gamescope_runtime: spawning detached ["sv : "Spawning ["sv)
                      << launch_cmd << "] in ["sv << working_dir << ']';
      // The gamescope runtime launches detached children with no compositor
      // shell of its own to interpret the shell-quoted isolation wrapper, so
      // route them through a shell; labwc children keep the direct path, which
      // is byte-identical to before.
      auto child = gamescope_private_runtime ?
        platf::run_command_shell(_app.elevated, launch_cmd, working_dir, cmd_env, _pipe.get(), ec, &_process_group) :
        platf::run_command(_app.elevated, true, launch_cmd, working_dir, cmd_env, _pipe.get(), ec, &_process_group);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd << "]: System: "sv << ec.message();
      }
      else {
        child.detach();
      }
      return true;
    };

    if (use_cage_compositor_for_session && !_app.detached.empty()) {
      if (gamescope_private_runtime) {
        // Attach/start gamescope without a primary child; launch all detached into it.
        if (!start_cage_with_runtime_fallback("")) {
          BOOST_LOG(error) << "session_manager: Failed to start gamescope runtime for detached app"sv;
          confighttp::emit_session_event("error", "Failed to start gamescope runtime");
          return launch_failure::refuse_if_unexplained(503, "private_runtime_start_failed", "The gamescope runtime did not start on the host.", "Check that gamescope is installed on the host; the host journal has its own error.");
        }
        _session_used_cage_compositor = true;
        cage_started_with_detached_client = true;
        confighttp::set_session_state(confighttp::session_state_e::game_launching);
        confighttp::emit_session_event("game_launching", "Launching " + _app.name);

        for (const auto &raw_cmd : _app.detached) {
          if (!spawn_detached_into_runtime(raw_cmd)) {
            return launch_failure::refuse(503, "gamescope_layer_unavailable", "The matching private Gamescope WSI layer is unavailable.");
          }
        }
      }
      else {
        // The kiosk primary client is launched by the runtime rather than by
        // spawn_detached_into_runtime, and it is the entry most likely to name a
        // Flatpak launcher, so it needs the same warning at its own launch site.
        warn_on_portal_display_hop(_app.detached[0]);
        const std::string game_cmd = session_launch_linux::sanitize_cage_command(_app.detached[0]);
        bool started = false;
        if (_epic_private_requested) {
          // Revalidate the retained original and both complete sampled admission checks
          // immediately before our one request. Later external launches are not excluded.
          const auto current = epic_library::resolve_saved(game_library::library_home_roots(), _epic_title->identity);
          if (!current || current->install_dir != _epic_title->install_dir || current->launch_executable != _epic_title->launch_executable ||
              current->data_root != _epic_title->data_root || current->platform != _epic_title->platform)
            return launch_failure::refuse(503, "epic_installation_changed", "This Epic installation changed before its private request.", "Finish the update in Epic and scan the library again; no private request was sent.");
          if (const auto refusal = admit_private_epic(*_epic_title, _epic_launcher_proof ? &*_epic_launcher_proof : nullptr)) return refusal;
          prepare_headless_gamepad_isolation();
          const bool appimage_under_isolation = gamepad_isolation_plan.strict_applied() && _epic_launcher_proof->appimage();
          // Isolated or not, the launcher runs from this file's mount, so End ends the mount after it.
          if (_epic_launcher_proof->appimage()) _epic_private_held_image = _epic_launcher_proof->path();
          if (appimage_under_isolation && !platf::epic::appimage_mounts_itself(*_epic_launcher_proof))
            return launch_failure::refuse(503, "epic_appimage_mount_unavailable", "This Epic AppImage can't be mounted ahead of Private Stream's controller isolation.",
              "Update Epic on the host desktop and scan the library again, set headless_gamepad_isolation to disabled, or use Mirror Desktop. No private request was sent.");
          const auto window = epic_request_birth_window();
          if (!window)
            return launch_failure::refuse(503, "epic_request_clock_unavailable", "A safe process-clock lower bound could not be recorded.", "Try again after checking the host's process clock; no Epic request was sent.");
          _epic_private_request_ticks = window->lower;
          _epic_private_birth_upper_ticks = window->upper;
          _session_used_cage_compositor = true; // Failed startup still owns only this generation's cleanup.
          confighttp::set_session_state(confighttp::session_state_e::cage_starting);
          confighttp::emit_session_event("cage_starting", "Starting Epic in Private Stream");
          // Never repeat a URI after a partial runtime/encoder failure. Empty probe
          // runtimes above carry no Epic request; the real startup is attempted once.
          started = start_cage_session(
            epic_private_startup_command(_epic_launcher_proof->path(), *_epic_title, game_cmd, appimage_under_isolation, command_with_gamepad_isolation),
            force_windowed_cage_for_gpu_native, strict_session_encoder);
          if (started) {
            std::string reason;
            const auto lease = stream_runtime::labwc::compositor_lease(
              _session_instance_id, capture_generation.private_wayland_socket);
            _epic_private_session = platf::epic::pin_private_session(lease, _session_instance_id, reason);
            if (!_epic_private_session) {
              _epic_private_grant_retired = true;
              BOOST_LOG(warning) << "Epic Private Stream: published session scope could not be pinned: " << reason;
              return launch_failure::refuse(503, "epic_private_scope_unavailable", "The new private session's process identity could not be retained safely.",
                "End this private session before trying again. The request was not repeated or redirected to the desktop.");
            }
          }
        } else {
          started = start_cage_with_runtime_fallback(game_cmd);
        }
        if (!started) {
          BOOST_LOG(error) << "session_manager: Failed to start cage with game"sv;
          confighttp::emit_session_event("error", "Failed to start cage compositor");
          return launch_failure::refuse_if_unexplained(503, "private_runtime_start_failed", "The private stream compositor did not start on the host.", "Check that labwc is installed on the host; the host journal has the compositor error, and the Doctor names the private runtime.");
        } else {
          _session_used_cage_compositor = true;
          cage_started_with_detached_client = true;
          confighttp::set_session_state(confighttp::session_state_e::game_launching);
          confighttp::emit_session_event("game_launching", "Launching " + _app.name);
        }
        // Launch remaining detached commands (if any) with cage's WAYLAND_DISPLAY
        for (size_t i = 1; i < _app.detached.size(); ++i) {
          spawn_detached_into_runtime(_app.detached[i]);
        }
      }
    } else if (use_cage_compositor_for_session && !nested_wsi_session) {
      // No detached commands — start cage empty, game will use _app.cmd
      if (!start_cage_with_runtime_fallback("")) {
        BOOST_LOG(error) << "session_manager: Failed to start cage compositor"sv;
        return stream_runtime::refuse_start_failure(private_runtime->backend_id());
      }
      _session_used_cage_compositor = true;
    } else if (nested_wsi_session) {
      // polaris-gamescope-session start already owns nested gamescope + Steam (prep-cmd).
      // _app.cmd is "wait"; do not attach idle or spawn a second compositor.
      _session_used_cage_compositor = false;
      confighttp::set_session_state(confighttp::session_state_e::game_launching);
      confighttp::emit_session_event("game_launching", "Launching " + _app.name + " (nested WSI)");
      BOOST_LOG(info) << "session_manager: nested WSI session ready (gamescope owned by polaris-gamescope-session)"sv;
    } else
#endif
    {
      // Non-cage path: launch detached commands normally. Detached-only apps
      // retain pidfd authority for their direct children so stop can reap exact
      // children even if they exit before /proc ownership scanning begins.
      const bool detached_only = !_app.detached.empty() && _app.cmd.empty();
      std::vector<std::string> detached_to_spawn = _app.detached;
#ifdef __linux__
      {
        const auto appid = steam_appid_for_context(_app);
        // Steam is asked by game id, and a title is found by the id its reaper carries: the same
        // for a Steam game, the upper half of the id for a shortcut to a non-Steam game.
        const auto reaper_appid = platf::steam_title::launch_appid(appid);
        const bool game_mode_live = platf::game_mode_host::session_live();
        bool table_complete = true;
        const auto title_table = platf::steam_title::read_process_table("/proc", &table_complete);
        if ((_keep_desktop_steam || _desktop_steam_preexisting) && !appid.empty() && !table_complete)
          return launch_failure::refuse(503, "steam_ownership_unavailable", "Steam game ownership could not be checked. Refresh before launching.", "Check host process visibility and try again.");
        const bool title_already_open = (game_mode_live || _keep_desktop_steam || _desktop_steam_preexisting) && !appid.empty() &&
                                        platf::steam_title::running(title_table, reaper_appid, getuid());
        if (game_mode_live && !appid.empty()) {
          detached_to_spawn = game_mode_detached_commands(_app.detached, appid, title_already_open);
        }
        _game_mode_launched_appid = game_mode_title_to_remember(reaper_appid, game_mode_live, title_already_open);
        if ((_keep_desktop_steam || _desktop_steam_preexisting) && !title_already_open && !appid.empty()) {
          _desktop_launched_appid = reaper_appid;
          _desktop_title_claim_deadline = std::chrono::steady_clock::now() + 30s;
        }
        if ((_keep_desktop_steam || _desktop_steam_preexisting) && title_already_open) {
          detached_to_spawn.erase(std::remove_if(detached_to_spawn.begin(), detached_to_spawn.end(), [](const auto &command) {
            return command_contains_steam_game_launch_uri(command) || command_contains_steam_applaunch(command);
          }), detached_to_spawn.end());
        }
        if (title_already_open) {
          BOOST_LOG(info) << "Steam title ["sv << _app.name << "] is already open; this stream joins it and leaves it open when ending"sv;
        }
      }
#endif
      for (auto &cmd : detached_to_spawn) {
        boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                                find_working_directory(cmd, _env) :
                                                boost::filesystem::path(_app.working_dir);
        BOOST_LOG(info) << "Spawning ["sv << cmd << "] in ["sv << working_dir << ']';
        auto detached_env = _env;
        bool desktop_steam_command = false;
#ifdef __linux__
        desktop_steam_command = _keep_desktop_steam && standalone_desktop_steam_launch(cmd);
        const bool unmanaged_epic_launcher = _app.source == "epic_launcher";
        if (desktop_steam_command || unmanaged_epic_launcher) {
          // Desktop Steam outlives the stream. Its bootstrap and children must not
          // carry the exact-generation credential that owns transient app cleanup.
          detached_env = desktop_steam_environment(std::move(detached_env));
        }
        // An Epic URI forwarder is not game ownership. In particular it must never enter
        // generic detached-child teardown (which can escalate). Only an explicit pidfd grant
        // below can close the observed title, and only with SIGTERM.
        desktop_steam_command = desktop_steam_command || unmanaged_epic_launcher;
#endif
        auto child = platf::run_command(_app.elevated, true, cmd, working_dir, detached_env, _pipe.get(), ec, nullptr);
        if (ec) {
          BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd << "]: System: "sv << ec.message();
        } else {
          if (detached_only && !desktop_steam_command) {
            const auto child_pid = static_cast<pid_t>(child.id());
            int pidfd_open_error = 0;
            auto child_pidfd = open_process_pidfd(child_pid, pidfd_open_error);
            if (!child_pidfd) {
              BOOST_LOG(error) << "process: could not retain pidfd authority for detached-only child pid="sv
                               << child_pid << " error="sv << std::strerror(pidfd_open_error);
              const int kill_result = kill(child_pid, SIGKILL);
              const int kill_error = errno;
              bool child_reaped = false;
              if (kill_result == 0 || kill_error == ESRCH) {
                const auto reap_deadline = std::chrono::steady_clock::now() + 1s;
                int status = 0;
                while (std::chrono::steady_clock::now() < reap_deadline) {
                  pid_t wait_result;
                  do {
                    wait_result = waitpid(child_pid, &status, WNOHANG);
                  } while (wait_result < 0 && errno == EINTR);
                  if (wait_result == child_pid || (wait_result < 0 && errno == ECHILD)) {
                    child_reaped = true;
                    break;
                  }
                  if (wait_result < 0) {
                    BOOST_LOG(warning) << "process: bounded waitpid failed for untracked detached-only child pid="sv
                                       << child_pid << " error="sv << std::strerror(errno);
                    break;
                  }
                  std::this_thread::sleep_for(10ms);
                }
              }
              if (!child_reaped) {
                _detached_child_authority_complete = false;
                _exact_generation_cleanup_complete = false;
                BOOST_LOG(error) << "process: detached-only child could not be proven reaped after pidfd authority failure pid="sv
                                 << child_pid;
              }
              (void) cleanup_tracked_detached_children_after_launch_failure();
              terminate_isolated_session_generation();
              child.detach();
              return launch_failure::refuse(503, "child_tracking_failed", "The app started but the host could not track its process, so the launch was rolled back.", "Launch again; if it repeats, send a support bundle from the host.");
            }
            _detached_child_pidfds.emplace_back(std::move(*child_pidfd));
          }
          child.detach();
        }
      }
    }

#ifdef __linux__
    // Set private-runtime environment for the app command (session_launch_linux).
    std::string effective_cmd = _app.cmd;
    auto launch_env = _env;
    if (!catalog_launch_command.empty()) {
      effective_cmd = std::move(catalog_launch_command);
      launch_env[local_game ? "POLARIS_SAVED_LOCAL_GAME" : "POLARIS_SAVED_EDEN_FILE"] = _app.catalog_file_binding;
    }
    std::string working_dir_cmd = effective_cmd;
    bool app_command_uses_cage_runtime = false;
    if (use_cage_compositor_for_session && private_runtime && private_runtime->is_running() && !_app.cmd.empty()) {
      effective_cmd = session_launch_linux::sanitize_cage_command(effective_cmd);
      working_dir_cmd = effective_cmd;
      app_command_uses_cage_runtime = true;
      if (!allow_cage_mangohud) {
        strip_mangohud_env(launch_env);
      }
      apply_gamepad_sdl_env(launch_env);
      if (gamescope_private_runtime) {
        if (!session_launch_linux::apply_gamescope_attach_env(launch_env, private_runtime, launch_session->enable_hdr)) {
          return launch_failure::refuse(503, "gamescope_layer_unavailable", "The private Gamescope WSI layer is unavailable.",
                                       "Check the Gamescope companion installation and the manifest named in the host log.");
        }
      }
      else {
        session_launch_linux::apply_labwc_child_env(launch_env, private_runtime);
        warn_on_portal_display_hop(_app.cmd);
      }
    }
    if (app_command_uses_cage_runtime) {
      effective_cmd = command_with_gamepad_isolation(effective_cmd);
    }
#else
    const std::string &effective_cmd = _app.cmd;
    const std::string &working_dir_cmd = effective_cmd;
    auto &launch_env = _env;
#endif

    if (_app.cmd.empty()) {
#ifdef __linux__
      if (cage_started_with_detached_client) {
        BOOST_LOG(info) << "App command is empty; continuing with cage startup client"sv;
      } else
#endif
      {
        BOOST_LOG(info) << "No commands configured; streaming the current session output"sv;
      }
      placebo = true;
    } else {
      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(working_dir_cmd, launch_env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << "Executing: ["sv << effective_cmd << "] in ["sv << working_dir << ']';
      _process = platf::run_command(_app.elevated, true, effective_cmd, working_dir, launch_env, _pipe.get(), ec, &_process_group);
      if (ec) {
        BOOST_LOG(warning) << "Couldn't run ["sv << effective_cmd << "]: System: "sv << ec.message();
        return -1;
      }
    }

#ifdef __linux__
    stop_guard_on_failed_launch.disable();
#endif

    _app_launch_time = std::chrono::steady_clock::now();
#ifdef __linux__
    capture_desktop_title();
#endif

#ifdef __linux__
    // A launch that lands on the host session instead of the private one still
    // connects, still streams, and still reports healthy; the client just sees an
    // empty compositor. Watch for a window and say so when none ever arrives, so
    // this surfaces as a stated failure rather than an unexplained black stream.
    if (use_cage_compositor_for_session && private_runtime && !gamescope_private_runtime) {
      std::string private_socket = private_runtime->wayland_socket();
      std::string private_x11_display = private_runtime->x11_display();
      const pid_t private_compositor_pid = private_runtime->pid();
      if (!private_socket.empty() && private_compositor_pid > 0) {
        std::thread attach_watch(
          [socket = std::move(private_socket),
           x11_display = std::move(private_x11_display),
           compositor_pid = private_compositor_pid,
           runtime_generation = _session_instance_id,
           app_name = _app.name]() {
            const auto started = std::chrono::steady_clock::now();
            bool reported_nested_gamescope = false;
            for (;;) {
              std::this_thread::sleep_for(private_session_attach::k_default_attach_poll);
              // Watching a pid rather than the shared runtime keeps this thread
              // off session state the main thread owns, and stops the watch dead
              // once the session it was launched for is gone.
              if (kill(compositor_pid, 0) != 0) {
                return;
              }

              // Checked before the attach verdict below, which returns as soon
              // as a window exists -- and a nested gamescope is what maps that
              // window, so its presence is observable on the same poll.
              if (!reported_nested_gamescope) {
                if (const auto nested = stream_runtime::gamescope_process::nested_gamescope_client(socket)) {
                  reported_nested_gamescope = true;
                  BOOST_LOG(error) << "private_session: a gamescope (pid "sv << *nested
                                   << ") is running as a client of the private compositor for ["sv
                                   << app_name << "]. This unsupported nesting can leave games blocked "sv
                                   << "behind Gamescope WSI errors or native dialogs that are not visible "sv
                                   << "in the stream. Launch the app without gamescope, or switch the "sv
                                   << "session to the gamescope stream mode so Polaris owns the gamescope "sv
                                   << "instead of nesting one."sv;
                  confighttp::emit_session_event(
                    "warning",
                    app_name + " is using an unsupported nested gamescope; games may stall behind an invisible Gamescope WSI error"
                  );
                }
              }
              const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started
              );
              const auto probe = private_session_attach::probe_private_session(socket, x11_display);
              const auto verdict = private_session_attach::evaluate(
                probe,
                elapsed,
                private_session_attach::k_default_attach_grace
              );
              if (verdict == private_session_attach::verdict_e::waiting) {
                continue;
              }
              if (verdict == private_session_attach::verdict_e::attached) {
                BOOST_LOG(info) << "private_session: ["sv << app_name
                                << "] attached to the private session with at least "sv
                                << probe.toplevel_count << " window(s)"sv;
                return;
              }
              if (verdict == private_session_attach::verdict_e::skipped) {
                BOOST_LOG(debug) << "private_session: attach watch ended without a measurement for ["sv
                                 << app_name << ']';
                return;
              }
              const auto startup_diagnostics =
                stream_runtime::labwc::startup_client_diagnostics(runtime_generation);
              BOOST_LOG(warning) << "private_session: ["sv << app_name
                                 << "] did not expose a managed window in the private session after "sv
                                 << std::chrono::duration_cast<std::chrono::seconds>(elapsed).count()
                                 << "s. Polaris cannot confirm whether the app rendered on the host desktop "sv
                                 << "or used an unenumerated fullscreen/XWayland surface. "sv
                                 << (startup_diagnostics ?
                                       "Generation-scoped evidence: "s +
                                         labwc_startup_diagnostics::describe_for_log(*startup_diagnostics) + ". " :
                                       "No generation-scoped startup-client evidence was available. "s)
                                 << "Check the client image before applying the Flatpak portal workaround. See docs/troubleshooting.md."sv;
              const auto event_message =
                startup_diagnostics && startup_diagnostics->shell_exit_status &&
                    *startup_diagnostics->shell_exit_status != 0 ?
                  app_name + " startup client exited with status " +
                    std::to_string(*startup_diagnostics->shell_exit_status) +
                    "; no private-session window appeared" :
                  app_name + " did not expose a managed private-session window; verify where it rendered";
              confighttp::emit_session_event(
                "warning",
                event_message
              );
              return;
            }
          }
        );
        attach_watch.detach();
      }
    }
#endif

  #ifdef _WIN32
    auto resetHDRThread = std::thread([this, enable_hdr = launch_session->enable_hdr]{
      // Windows doesn't seem to be able to set HDR correctly when a display is just connected / changed resolution,
      // so we have tooggle HDR for the virtual display manually after a delay.
      auto retryInterval = 200ms;
      while (is_changing_settings_going_to_fail()) {
        if (retryInterval > 2s) {
          BOOST_LOG(warning) << "Restoring HDR settings failed due to retry timeout!";
          return;
        }
        std::this_thread::sleep_for(retryInterval);
        retryInterval *= 2;
      }

      retryInterval = 200ms;
      while (this->display_name.empty()) {
        if (retryInterval > 2s) {
          BOOST_LOG(warning) << "Not getting current display in time! HDR will not be toggled.";
          return;
        }
        std::this_thread::sleep_for(retryInterval);
        retryInterval *= 2;
      }

      // We should have got the actual streaming display by now
      std::string currentDisplay = this->display_name;
      auto currentDisplayW = platf::from_utf8(currentDisplay);

      initial_hdr = VDISPLAY::getDisplayHDRByName(currentDisplayW.c_str());

      if (config::video.dd.hdr_option == config::video_t::dd_t::hdr_option_e::automatic) {
        mode_changed_display = currentDisplay;

        // Try turn off HDR whatever
        // As we always have to apply the workaround by turining off HDR first
        VDISPLAY::setDisplayHDRByName(currentDisplayW.c_str(), false);

        if (enable_hdr) {
          if (VDISPLAY::setDisplayHDRByName(currentDisplayW.c_str(), true)) {
            BOOST_LOG(info) << "HDR enabled for display " << currentDisplay;
          } else {
            BOOST_LOG(info) << "HDR enable failed for display " << currentDisplay;
          }
        }
      } else if (initial_hdr) {
        if (VDISPLAY::setDisplayHDRByName(currentDisplayW.c_str(), false) && VDISPLAY::setDisplayHDRByName(currentDisplayW.c_str(), true)) {
          BOOST_LOG(info) << "HDR toggled successfully for display " << currentDisplay;
        } else {
          BOOST_LOG(info) << "HDR toggle failed for display " << currentDisplay;
        }
      }
    });

    resetHDRThread.detach();
  #endif

#ifdef __linux__
    // A paused app is still resumable. Its inhibitor follows the app generation
    // through reconnect, independent of how many media sessions attach to it.
    _session_inhibitor = std::move(session_state.inhibitor);
#endif
    fg.disable();

#if defined POLARIS_TRAY && POLARIS_TRAY >= 1
    system_tray::update_tray_playing(_app.name);
#endif

    return 0;
  }

#ifdef __linux__
  void proc_t::capture_desktop_title() {
    if ((!_keep_desktop_steam && !_desktop_steam_preexisting) || _desktop_launched_appid.empty() || _desktop_title_root ||
        std::chrono::steady_clock::now() > _desktop_title_claim_deadline) return;
    bool complete = false;
    const auto table = platf::steam_title::read_process_table("/proc", &complete);
    if (complete) _desktop_title_root = platf::steam_title::root(table, _desktop_launched_appid, getuid());
  }

  bool proc_t::close_desktop_title() {
    if (_desktop_launched_appid.empty()) return true;
    capture_desktop_title();
    bool complete = false;
    const auto table = platf::steam_title::read_process_table("/proc", &complete);
    if (!complete) return false;
    if (!platf::steam_title::running(table, _desktop_launched_appid, getuid())) {
      // A delayed launch could still arrive. Keep the output until the claim
      // window ends, then an absent title needs no shutdown.
      if (!_desktop_title_root && std::chrono::steady_clock::now() < _desktop_title_claim_deadline) return false;
      _desktop_launched_appid.clear();
      return true;
    }
    const auto root = platf::steam_title::root(table, _desktop_launched_appid, getuid());
    if (_desktop_title_root && std::none_of(table.begin(), table.end(), [&](const auto &row) {
          return row.pid == _desktop_title_root->pid && row.start_ticks == _desktop_title_root->start_ticks;
        })) {
      _desktop_launched_appid.clear();
      return true;
    }
    if (!root || !_desktop_title_root) return false;
    if (root->pid != _desktop_title_root->pid || root->start_ticks != _desktop_title_root->start_ticks) {
      // The launch we owned ended. A later launch of this appid belongs to the desktop.
      _desktop_launched_appid.clear();
      return true;
    }
    (void) platf::steam_title::ask_to_close(_desktop_launched_appid, &*_desktop_title_root);
    const auto deadline = std::chrono::steady_clock::now() + _app.exit_timeout;
    do {
      const auto fresh = platf::steam_title::read_process_table("/proc", &complete);
      if (!complete) return false;
      if (std::none_of(fresh.begin(), fresh.end(), [&](const auto &row) {
            return row.pid == root->pid && row.start_ticks == root->start_ticks;
          })) {
        _desktop_launched_appid.clear();
        return true;
      }
      std::this_thread::sleep_for(50ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false; // No force kill: keep the output and owner for an End retry.
  }
#endif

#ifdef __linux__
  platf::epic::observation_t proc_t::retain_epic_private_game() {
    if (_epic_grant) {
      auto observed = platf::epic::inspect(*_epic_grant);
      if (!observed.available) _epic_private_grant_retired = true;
      return observed; // Never drop a retired grant to look for a replacement.
    }
    if (_epic_private_grant_retired)
      return {false, "private_claim_retired", "", "unknown", 0, 0};
    if (!_epic_private_requested || !_epic_title || !_epic_private_session || !_epic_private_request_ticks ||
        _epic_private_birth_upper_ticks < _epic_private_request_ticks) {
      _epic_private_grant_retired = true;
      return {false, "private_scope_unavailable", "", "unknown", 0, 0};
    }
    const auto &title = *_epic_title;
    const auto current = epic_library::resolve_saved(game_library::library_home_roots(), title.identity);
    if (!current || current->install_dir != title.install_dir || current->launch_executable != title.launch_executable ||
        current->data_root != title.data_root || current->platform != title.platform) {
      _epic_private_grant_retired = true;
      return {false, "private_installation_changed", "", "unknown", 0, 0};
    }
    const auto target = epic_process_title(title);
    auto observed = platf::epic::observe_in_session(target, *_epic_private_session, _epic_private_request_ticks);
    // Lazy status or End may arrive much later. Bound the candidate's birth,
    // not when the owner opens Mission Control or ends a long-running game.
    switch (platf::epic::private_claim(observed, _epic_private_request_ticks, _epic_private_birth_upper_ticks)) {
      case platf::epic::private_claim_t::keep_looking:
        return observed;
      case platf::epic::private_claim_t::retire:
        _epic_private_grant_retired = true;
        if (observed.available) return {false, "private_game_outside_birth_window", "", "unknown", 0, 0};
        return observed;
      case platf::epic::private_claim_t::retain:
        break;
    }
    std::string error;
    _epic_grant = platf::epic::adopt_in_session(target, *_epic_private_session, _epic_private_request_ticks, observed, error);
    if (!_epic_grant) {
      _epic_private_grant_retired = true;
      return {false, "private_adoption_refused", "", "unknown", 0, 0};
    }
    _epic_grant_revision = _session_instance_id + ":" + observed.revision;
    observed = platf::epic::inspect(*_epic_grant);
    if (!observed.available) _epic_private_grant_retired = true;
    return observed;
  }
#endif

  platf::epic::capture_result_t proc_t::remember_epic_launcher(platf::epic::capture_origin_t origin) {
#ifdef __linux__
    auto &sync = session_lifecycle_sync();
    std::uint64_t generation;
    {
      std::lock_guard<std::recursive_mutex> lock(sync.mutex);
      generation = _epic_setup.generation();
    }
    std::string reason;
    auto proof = platf::epic::prove_launcher(reason);
    // Best effort; failure does not erase an otherwise valid retained proof or grant authority.
    if (!proof) return {platf::epic::capture_state_t::unavailable, generation, reason};
    platf::epic::setup_history_t retained;
    platf::epic::capture_result_t result;
    {
      std::lock_guard<std::recursive_mutex> lock(sync.mutex);
      if (generation != _epic_setup.generation())
        return {platf::epic::capture_state_t::superseded, _epic_setup.generation(), "setup_generation_changed"};
      retained = _epic_setup; // Keep displaced metadata alive until the lock is released.
      result = _epic_setup.capture(*proof, origin);
      _epic_launcher_proof = std::move(proof);
    }
    return result;
#else
    (void) origin;
    return {platf::epic::capture_state_t::unsupported, 0, "epic_linux_only"};
#endif
  }

  epic_library::snapshot_t proc_t::epic_setup_metadata(const std::vector<std::filesystem::path> &) {
    return {};
  }

  epic_scan_result_t proc_t::scan_epic_library(const std::vector<std::filesystem::path> &) {
    epic_scan_result_t out {};
    out.snapshot.warnings.emplace_back("No installed package provides official Epic discovery.");
    return out;
  }

  epic_setup_read_t proc_t::read_epic_setup(const std::optional<epic_library::identity_t> &,
                                           platf::epic::prerequisite_state_t) {
    epic_setup_read_t out {};
    out.facts.reason = "source_unavailable";
    return out;
  }

  std::pair<int, nlohmann::json> proc_t::epic_session_control(const std::string &action,
      const std::string &session_id, const std::string &revision, bool confirmed) {
    const auto refused = [](int status, const char *code, const char *error) -> std::pair<int, nlohmann::json> {
      return {status, {{"status", false}, {"code", code}, {"error", error}}};
    };
#ifndef __linux__
    return refused(501, "unsupported_platform", "Epic Preview requires a Linux host.");
#else
    auto guard = session_snapshot_guard_t::try_acquire(*_session_lifecycle_gate);
    if (!guard.owns_snapshot()) return refused(409, "session_busy", "A stream is starting or ending. Refresh before confirming.");
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lock(sync.mutex);
    if (!_epic_title || !_launch_session || _app.source != "epic_launcher" || _app_id <= 0) {
      if (!action.empty()) return refused(409, "session_ended", "This Epic session has ended. No permission was changed.");
      return {200, {{"status", true}, {"version", 1}, {"available", false}}};
    }
    if (_epic_private_requested) {
      if (!action.empty())
        return refused(409, "session_managed", "Private Stream owns this session. Manual game adoption or release is unavailable.");
      const auto observed = retain_epic_private_game();
      const auto game = platf::epic::private_game_state(bool(_epic_grant), _epic_private_grant_retired, observed,
        epic_boottime_ticks(), _epic_private_birth_upper_ticks);
      // Past its launch window, a game never seen in the session may have opened on the desktop. The
      // claim stays open: an exact game born inside the window is still retained if it shows later.
      const bool unseen_after_window = game == platf::epic::private_game_t::unverified &&
        !_epic_private_grant_retired && observed.reason == "game_not_observed";
      const char *message = game == platf::epic::private_game_t::managed ?
        "Private Stream retains this exact requested game. End asks it to close, allows a bounded Epic grace period, then ends the whole private session, including Epic and any additional in-session games. Disconnect and Resume preserve it. Cloud-sync completion is not known." :
        game == platf::epic::private_game_t::waiting ?
        "The requested game is not currently observed. Only an exact game born within the original 30-second request window can be retained, even at a later End. End closes the whole private session; no other title can acquire this game's individual close authority." :
        unseen_after_window ?
        "The requested game has not appeared in this private session within its 30-second launch window, so Polaris can't verify it. If it opened on the host desktop instead, that copy isn't part of this session and End won't close it. A game born inside the window can still be retained if it appears later. End closes the whole private session." :
        "The requested game was born outside its one-shot launch window or its identity could not be retained. It will not be replaced automatically. End still ends the whole private session; exact-game graceful closure is not confirmed.";
      return {200, {{"status", true}, {"version", 1}, {"available", true}, {"state", "session_managed"},
        {"game_state", game == platf::epic::private_game_t::managed ? "managed" : (game == platf::epic::private_game_t::waiting ? "waiting" : "unavailable")},
        {"code", unseen_after_window ? std::string {"game_not_observed_after_launch_window"} : observed.reason}, {"app_uuid", _app.uuid}, {"app_name", _app.name},
        {"session_id", _session_instance_id}, {"revision", _epic_grant_revision},
        {"runtime", observed.runtime}, {"can_adopt", false}, {"can_release", false},
        {"uninspected_process_count", observed.uninspected_process_count}, {"message", message}}};
    }
    if (_launch_session->expected_stream_mode != "desktop_display" || _session_instance_id.empty())
      return refused(409, "unsupported_mode", "Epic controls are available only for this Mirror Desktop session.");
    const auto &t = *_epic_title;
    const platf::epic::title_t target {t.identity.namespace_id, t.identity.item_id, t.identity.artifact_id,
      t.install_dir, t.launch_executable, t.data_root, t.platform};
    auto observed = _epic_grant ? platf::epic::inspect(*_epic_grant) : platf::epic::observe(target);
    const auto current_revision = _epic_grant ? _epic_grant_revision : _session_instance_id + ":" + observed.revision;
    if (!action.empty()) {
      if (session_id != _session_instance_id || revision != current_revision || (!_epic_grant && observed.revision.empty()))
        return refused(409, "stale_observation", "The session or observed game changed. Refresh and confirm again.");
      if (action == "release") {
        _epic_grant.reset(); // Closing a pidfd is not a signal.
        _epic_grant_revision.clear();
      } else if (action == "adopt") {
        if (!confirmed) return refused(400, "confirmation_required", "Confirm that Polaris may close this currently observed game.");
        if (_epic_grant) return refused(409, "already_managed", "This game already has your permission.");
        const auto current = epic_library::resolve_saved(game_library::library_home_roots(), t.identity);
        if (!current || current->install_dir != t.install_dir || current->launch_executable != t.launch_executable ||
            current->data_root != t.data_root || !observed.available)
          return refused(409, "game_unavailable", "The installation or game observation changed. No permission was granted.");
        std::string error;
        _epic_grant = platf::epic::adopt(target, observed, error);
        if (!_epic_grant) return refused(409, "adoption_refused", "The exact game could not be retained safely. No permission was granted.");
        _epic_grant_revision = current_revision;
      } else return refused(400, "invalid_action", "Unknown Epic session action.");
    }
    const bool managed = static_cast<bool>(_epic_grant);
    const bool available = observed.available;
    const char *state = managed ? (available ? "managed" : "unavailable") :
      (available ? "confirmable" : (observed.reason == "game_not_observed" ? "unmanaged" : "unavailable"));
    nlohmann::json result {{"status", true}, {"version", 1}, {"available", true},
      {"app_uuid", _app.uuid}, {"app_name", _app.name}, {"session_id", _session_instance_id},
      {"revision", current_revision}, {"runtime", observed.runtime.empty() ? "unknown" : observed.runtime},
      {"uninspected_process_count", observed.uninspected_process_count},
      {"state", state},
      {"can_adopt", !managed && available}, {"can_release", managed},
      {"message", managed ? (available ? "End Session or Mission Control Disconnect Client may close this exact game. Disconnect in the streaming client leaves it running." :
        "The retained game cannot currently be verified. Polaris will not switch to a replacement process.") :
        (available ? "This observed game may have been started outside Polaris. You decide whether End Session may close it." :
        "Games are left running by default. Open the game on the host; permission is offered only when its exact instance can be verified.")}};
    return {200, std::move(result)};
#endif
  }

  std::pair<int, nlohmann::json> proc_t::desktop_steam_control(const std::string &unique_id, bool can_launch,
    const std::string &action, const std::string &revision, bool confirm_game_quit) {
    auto blocked = [&](int status, std::string code, std::string message) -> std::pair<int, nlohmann::json> {
      return {status, {{"version", 1}, {"status", false}, {"state", "unavailable"},
        {"code", std::move(code)}, {"error", std::move(message)}}};
    };
    if (!can_launch) return blocked(403, "permission_denied", "This device may watch but not control Steam.");
#ifndef __linux__
    return blocked(501, "unsupported_platform", "Desktop Steam controls require a Linux host.");
#else
    auto guard = session_snapshot_guard_t::try_acquire(*_session_lifecycle_gate);
    if (!guard.owns_snapshot()) return blocked(409, "session_busy", "A stream is starting or ending. Refresh Steam status.");
    const auto sessions = rtsp_stream::session_snapshot(unique_id);
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    if (platf::game_mode_host::session_live() || _session_started_in_game_mode)
      return blocked(409, "game_mode", "Steam belongs to Game Mode. Use its own Steam controls.");
    const bool has_session = _app_id > 0 || sessions.active_sessions != 0 || sessions.pending_sessions != 0;
    if (has_session && (!_launch_session || !boost::iequals(_launch_session->unique_id, unique_id) ||
        sessions.requester_role == rtsp_stream::session_role_e::viewer))
      return blocked(403, "session_not_owned", "Another device owns this stream. Steam controls are unavailable.");
    if (has_session && (_launch_session->expected_stream_mode != "host_virtual_display" &&
                        _launch_session->expected_stream_mode != "desktop_display"))
      return blocked(409, "private_runtime", "These controls manage desktop Steam. End or resume a private stream using its session controls.");
    if (_host_virtual_cleanup_pending || _retained_steam_shutdown)
      return blocked(409, "cleanup_pending", "Finish ending the current session before controlling Steam.");

    // A fresh same-account observation. Unreadable ownership is unavailable,
    // never interpreted as stopped. Private Steam is never a desktop target.
    auto observe = [&]() -> std::optional<nlohmann::json> {
      bool running = false, game_active = false;
      std::vector<std::string> identities;
      std::error_code error;
      for (std::filesystem::directory_iterator it {"/proc", error}, end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();
        if (!proc_pid_dir_name(name)) continue;
        const auto pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        struct stat info {};
        if (::stat(it->path().c_str(), &info) != 0) { if (errno == ENOENT) continue; return std::nullopt; }
        if (info.st_uid != getuid()) continue;
        const auto comm_read = read_proc_status_file_result(pid, "comm");
        const auto cmdline = read_proc_status_file_result(pid, "cmdline");
        const auto status = read_proc_status_file_result(pid, "status");
        if (!comm_read.ok() || !cmdline.ok() || !status.ok()) {
          if (process_vanished_during_proc_read(comm_read.error) || process_vanished_during_proc_read(cmdline.error) ||
              process_vanished_during_proc_read(status.error)) continue;
          return std::nullopt;
        }
        auto comm = boost::trim_copy(comm_read.bytes);
        const bool game = (comm == "reaper" || comm == "steam-launch-wr") && cmdline.bytes.find("SteamLaunch") != std::string::npos;
        if (game) {
          game_active = true;
          const auto start = read_proc_status_file_result(pid, "stat");
          if (!start.ok()) return std::nullopt;
          const auto ticks = proc_start_time_from_stat(start.bytes);
          if (!ticks) return std::nullopt;
          identities.push_back("g" + name + ":" + std::to_string(*ticks));
        }
        if (!is_active_desktop_steam_client_process(comm, proc_argv0_from_cmdline(cmdline.bytes), cmdline.bytes, status.bytes)) continue;
        const auto environ = read_proc_status_file_result(pid, "environ");
        const auto start = read_proc_status_file_result(pid, "stat");
        if (!environ.ok() || !start.ok() || !proc_start_time_from_stat(start.bytes)) return std::nullopt;
        if (proc_environ_is_polaris_private_session(environ.bytes)) return std::nullopt;
        if (!proc_environ_contains_exact_entry(environ.bytes, "HOME", account_home_directory())) return std::nullopt;
        running = true;
        if (comm != "steamwebhelper")
          identities.push_back("s" + name + ":" + std::to_string(*proc_start_time_from_stat(start.bytes)));
      }
      if (error) return std::nullopt;
      const auto pipe = steam_instance_pipe_path();
      if (!running && (!pipe || steam_instance_pipe_listener_active(*pipe))) return std::nullopt;
      std::sort(identities.begin(), identities.end());
      std::string fingerprint;
      for (const auto &identity : identities) fingerprint += identity + ";";
      return nlohmann::json {{"version", 1}, {"status", true}, {"state", running ? "running" : "stopped"},
        {"game_active", game_active}, {"revision", std::to_string(std::hash<std::string> {}(fingerprint))},
        {"keep_running_default", config::sunshine.keep_desktop_steam_running},
        {"effective_keep_running", has_session ? (_keep_desktop_steam || _desktop_steam_preexisting) : config::sunshine.keep_desktop_steam_running}};
    };
    auto state = observe();
    if (!state) return blocked(409, "ownership_unavailable", "Steam ownership could not be checked. Refresh before continuing.");
    if (action.empty()) return {200, *state};
    if (action != "open" && action != "big_picture" && action != "quit")
      return blocked(400, "invalid_action", "Choose Open Steam, Open Big Picture or Quit Steam.");
    if (revision.empty() || revision != state->at("revision").get<std::string>())
      return blocked(409, "stale_status", "Steam changed since it was checked. Refresh and try again.");
    if (action == "quit" && state->at("game_active").get<bool>() && !confirm_game_quit)
      return blocked(409, "confirmation_required", "A game is running. Quitting Steam may close it. Confirm Quit Steam to continue.");
    auto env = has_session ? _env : boost::this_process::environment();
    env = desktop_steam_environment(std::move(env));
    env["HOME"] = account_home_directory();
    std::error_code command_error;
    if (action == "quit") {
      if (state->at("state") == "stopped") { (*state)["accepted"] = true; return {200, *state}; }
      const auto home = std::optional<std::string> {account_home_directory()};
      const auto pipe = steam_instance_pipe_path(home, home);
      const auto remote = steam_remote_command_path(home, home);
      if (!pipe || !steam_instance_pipe_listener_active(*pipe) || !remote || access(remote->c_str(), X_OK) != 0)
        return blocked(409, "remote_unavailable", "Steam's forwarding client is unavailable. Quit Steam on the host.");
      boost::filesystem::path working_dir {*home};
      auto child = run_steam_remote_shutdown_without_launch(*remote, working_dir, env, nullptr, command_error);
      if (!command_error) child.detach();
    } else {
      bool desktop_available = false;
      const auto socket_available = [](const std::string &path) {
        struct stat info {};
        return ::stat(path.c_str(), &info) == 0 && S_ISSOCK(info.st_mode) &&
          (info.st_uid == getuid() || info.st_uid == 0);
      };
      const auto wayland = env.find("WAYLAND_DISPLAY"), runtime = env.find("XDG_RUNTIME_DIR"), display = env.find("DISPLAY");
      if (wayland != env.end() && !wayland->to_string().empty()) {
        const auto socket = std::filesystem::path(wayland->to_string());
        if (socket.is_absolute()) desktop_available = socket_available(socket.string());
        else if (runtime != env.end()) desktop_available = socket_available((std::filesystem::path(runtime->to_string()) / socket).string());
      }
      if (display != env.end()) {
        const auto value = display->to_string();
        if (value.size() > 1 && value[0] == ':') {
          const auto number = value.substr(1, value.find('.') == std::string::npos ? std::string::npos : value.find('.') - 1);
          if (!number.empty() && std::all_of(number.begin(), number.end(), [](unsigned char c) { return std::isdigit(c); }))
            desktop_available = desktop_available || socket_available("/tmp/.X11-unix/X" + number);
        }
      }
      if (!desktop_available)
        return blocked(409, "desktop_unavailable", "No desktop session is available for Steam. Sign in to the host desktop first.");
      boost::system::error_code error;
      boost::filesystem::path working_dir {account_home_directory()};
      auto child = platf::run_command(false, true, action == "open" ? "setsid steam steam://open/main" : "setsid steam -gamepadui",
        working_dir, env, nullptr, error, nullptr);
      if (error) command_error = std::error_code(error.value(), std::system_category());
      else child.detach();
    }
    if (command_error) return blocked(503, "dispatch_failed", "Steam did not accept the command. Refresh before retrying.");
    state = observe();
    if (!state) return blocked(409, "outcome_unavailable", "The command was sent but Steam's state could not be checked. Refresh; do not repeat automatically.");
    (*state)["accepted"] = true;
    return {200, *state};
#endif
  }

  int proc_t::running() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
#ifndef _WIN32
    // On POSIX OSes, we must periodically wait for our children to avoid
    // them becoming zombies. This must be synchronized carefully with
    // calls to bp::wait() and platf::process_group_running() which both
    // invoke waitpid() under the hood.
    auto reaper = util::fail_guard([]() {
      util::posix_children::reap_unowned_children();
    });
#endif

    if (_app_id == 0) {
      return 0;
    }

#ifdef __linux__
    capture_desktop_title();
    if (_host_virtual_cleanup_pending) {
      // This is retained shutdown authority, not proof that a process lives or
      // permission to resume. Preserve the owner-visible app for another End.
      return _app_id;
    }
#endif
    if (placebo) {
      return _app_id;
    } else if (_app.wait_all && _process_group && platf::process_group_running((std::uintptr_t) _process_group.native_handle())) {
      // The app is still running if any process in the group is still running
      return _app_id;
    } else if (_process.running()) {
      // The app is still running only if the initial process launched is still running
      return _app_id;
    } else if (_app.auto_detach && std::chrono::steady_clock::now() - _app_launch_time < 5s) {
      BOOST_LOG(info) << "App exited with code ["sv << _process.native_exit_code() << "] within 5 seconds of launch. Treating the app as a detached command."sv;
      BOOST_LOG(info) << "Adjust this behavior in the Applications tab or apps.json if this is not what you want."sv;
      placebo = true;

    #if defined POLARIS_TRAY && POLARIS_TRAY >= 1
      if (_process.native_exit_code() != 0) {
        system_tray::update_tray_launch_error(proc::proc.get_last_run_app_name(), _process.native_exit_code());
      }
    #endif

      return _app_id;
    }

    // A Console stop owns cleanup from its admission callback through the selected media joins.
    // Report this exited child's liveness without consuming the owner's one-shot return binding.
#ifdef __linux__
    if (sync.console_cleanup_owner) return 0;
#endif
    // Perform cleanup actions now if needed
    if (_process) {
      // A program that ends at once, as one whose files are gone does inside its wrapper, used to end
      // the session with nothing in the log or the client's event saying it had exited, or how.
      const auto ran_for = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - _app_launch_time);
      if (ran_for < k_early_exit_window) {
        _host_end_reason = early_exit_reason(_process.native_exit_code(), ran_for);
        BOOST_LOG(warning) << "App ["sv << _app.name << "]: "sv << _host_end_reason << "; ending the session"sv;
      }
      terminate_impl(false, true);
    }

    return 0;
  }

  void proc_t::resume() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    BOOST_LOG(info) << "Session resuming for app [" << _app_name << "].";
    _client_session_report_recorded = false;
    _client_session_report_recorded_at = {};
    _client_session_report_recorded_unique_id.clear();

    if (!_app.state_cmds.empty()) {
      auto exec_thread = std::thread([cmd_list = _app.state_cmds, app_working_dir = _app.working_dir, _env = _env]() mutable {

        _env["POLARIS_APP_STATUS"] = "RESUMING";

        std::error_code ec;
        auto _state_resume_it = std::begin(cmd_list);

        for (; _state_resume_it != std::end(cmd_list); ++_state_resume_it) {
          auto &cmd = *_state_resume_it;

          // Skip empty commands
          if (cmd.do_cmd.empty()) {
            continue;
          }

          boost::filesystem::path working_dir = app_working_dir.empty() ?
                                                  find_working_directory(cmd.do_cmd, _env) :
                                                  boost::filesystem::path(app_working_dir);
          BOOST_LOG(info) << "Executing Resume Cmd: ["sv << cmd.do_cmd << "] elevated: " << cmd.elevated;
          auto child = platf::run_command(cmd.elevated, true, cmd.do_cmd, working_dir, _env, nullptr, ec, nullptr);

          if (ec) {
            BOOST_LOG(error) << "Couldn't run ["sv << cmd.do_cmd << "]: System: "sv << ec.message();
            break;
          }

          // Unbounded on purpose: this loop runs on a detached thread that
          // holds no lock, so a long-running resume command blocks nothing.
          child.wait();

          auto ret = child.exit_code();
          if (ret != 0 && ec != std::errc::permission_denied) {
            BOOST_LOG(error) << '[' << cmd.do_cmd << "] failed with code ["sv << ret << ']';
            break;
          }
        }
      });

      exec_thread.detach();
    }
  }

  void proc_t::pause(std::uint64_t expected_ending_session_generation) {
    auto &sync = session_lifecycle_sync();
    std::unique_lock<std::recursive_mutex> lifecycle_lock(sync.mutex);
    if (_app_id <= 0) {
      BOOST_LOG(info) << "Session already stopped, do not run pause commands.";
      return;
    }

    if (_app.terminate_on_pause) {
      const auto app_name = _app_name;
      lifecycle_lock.unlock();
      BOOST_LOG(info) << "Terminating app [" << app_name << "] when all clients are disconnected. Pause commands are skipped.";
      terminate();
      return;
    }

    BOOST_LOG(info) << "Session pausing for app [" << _app_name << "].";

    // The private trace's one row for this pause: the ended session and history writer result it
    // used. With the trace off nothing is read, copied or passed to the writer.
    std::optional<vrr_trace::host_history_run_t> trace_run;
    ai_optimizer::history_writer_observation_t writer;
    if (vrr_trace::enabled()) {
      trace_run.emplace();
      trace_run->expected_session_generation = expected_ending_session_generation;
      trace_run->capture_generation = _session_generation;
      trace_run->client_report_recorded = _client_session_report_recorded;
      if (_launch_session) {
        trace_run->launch_policy = _launch_session->trace_display_policy;
      }
    }

    // Record session quality for AI feedback loop
    if (ai_optimizer::is_enabled() && _launch_session) {
      auto stats = stream_stats::get_current();
      if (trace_run) {
        copy_ended_session_for_trace(*trace_run, stats.last_session);
      }
      if (_client_session_report_recorded) {
        if (trace_run) {
          trace_run->writer_skip = "client_report_recorded";
        }
        BOOST_LOG(info) << "AI session feedback already recorded from the client report; skipping host-side duplicate for ["
                        << _launch_session->device_name << ":" << _app.name << "]";
      } else if (stats.streaming || stats.fps > 0) {
        ai_optimizer::session_history_t session;
        session.avg_fps = stats.fps;
        session.avg_latency_ms = stats.latency_ms;
        session.avg_bitrate_kbps = stats.bitrate_kbps;
        session.packet_loss_pct = stats.packet_loss_available ? stats.packet_loss : 0.0;
        session.last_fps = stats.fps;
        session.last_target_fps = session_grading_target_fps(stats);
        session.last_latency_ms = stats.latency_ms;
        session.last_bitrate_kbps = stats.bitrate_kbps;
        session.last_packet_loss_pct = session.packet_loss_pct;
        session.last_packet_loss_source = stats.packet_loss_available ? stats.packet_loss_source : "unavailable";
        session.last_codec = stats.codec;
        session.last_end_reason = "host_pause";
        session.session_count = 1;
        session.last_optimization_source = _launch_session->optimization_source;
        session.last_optimization_confidence = _launch_session->optimization_confidence;
        session.last_recommendation_version = _launch_session->optimization_recommendation_version;
        session.last_quality_grade = grade_session_quality(stats, session.last_target_fps);
        session.quality_grade = session.last_quality_grade;
        session.codec = session.last_codec;
        const auto device_profile = device_db::get_device(_launch_session->device_name);
        const bool mobile_client =
          device_profile &&
          (device_profile->type == "handheld" || device_profile->type == "phone");

        const auto classification = classify_host_pause_session(
          stats,
          session.last_target_fps,
          _launch_session->virtual_display
        );
        const bool network_risk = classification.network_risk;
        const bool pacing_risk = classification.pacing_risk;
        const bool capture_fallback = classification.capture_fallback;
        const auto &capture_path = classification.capture_path;
        const bool hdr_risk = classification.hdr_risk;
        const auto &codec_lower = classification.codec_lower;
        const bool av1_codec = classification.av1_codec;
        const bool decoder_risk = classification.decoder_risk;
        const bool virtual_display_risk = classification.virtual_display_risk;
        const bool host_render_limited = classification.host_render_limited;

        session.last_network_risk = network_risk ? "elevated" : "normal";
        session.last_decoder_risk = decoder_risk ? "elevated" : "normal";
        session.last_hdr_risk = hdr_risk ? "elevated" : "normal";
        if (_launch_session->virtual_display) {
          session.last_capture_path = capture_fallback ? "virtual_display_" + capture_path : "virtual_display";
        } else if (capture_fallback) {
          session.last_capture_path = capture_path;
        } else if (stats.runtime_effective_headless) {
          session.last_capture_path = "headless";
        } else {
          session.last_capture_path = capture_path == "gpu_native" ? "gpu_native" : "desktop";
        }
        session.last_primary_issue = classification.primary_issue;
        session.last_issues = classification.issues;
        session.last_health_grade = classification.health_grade;
        session.last_safe_bitrate_kbps =
          stats.adaptive_target_bitrate_kbps > 0 ? stats.adaptive_target_bitrate_kbps :
          stats.bitrate_kbps > 0 ? static_cast<int>(std::lround(static_cast<double>(stats.bitrate_kbps) * (session.last_health_grade == "good" ? 1.0 : 0.75))) :
          0;
        session.last_safe_codec =
          decoder_risk ? "hevc" :
          av1_codec ? "av1" :
          (codec_lower.find("hevc") != std::string::npos || codec_lower.find("h265") != std::string::npos) ? "hevc" :
          (codec_lower.find("h264") != std::string::npos || codec_lower.find("avc") != std::string::npos) ? "h264" :
          "";
        session.last_safe_display_mode =
          (_launch_session && _launch_session->mirror_desktop) ? "desktop_display" :
          (virtual_display_risk || config::video.linux_display.headless_mode) ? "headless" :
          (_launch_session->virtual_display ? "virtual_display" : "headless");
        session.last_safe_target_fps = ai_optimizer::derive_safe_target_fps(
          session.last_target_fps,
          session.last_fps,
          0.0,
          0.0,
          0.0,
          mobile_client,
          session.last_health_grade != "good",
          pacing_risk || host_render_limited
        );
        if (stats.dynamic_range > 0) {
          session.last_safe_hdr = !hdr_risk;
        }
        session.last_relaunch_recommended =
          hdr_risk ||
          decoder_risk ||
          virtual_display_risk ||
          (
            session.last_safe_target_fps > 0.0 &&
            session.last_target_fps > 0.0 &&
            session.last_safe_target_fps < session.last_target_fps
          );

        ai_optimizer::record_session(_launch_session->device_name, _app.name, session, trace_run ? &writer : nullptr);
        if (trace_run) {
          trace_run->writer_called = true;
          trace_run->writer_feedback = ai_optimizer::name(writer.feedback);
          trace_run->writer_merge = ai_optimizer::name(writer.merge);
          trace_run->writer_write = ai_optimizer::name(writer.write);
        }
      } else if (trace_run) {
        trace_run->writer_skip = "legacy_hot_sample_gate";
      }
    } else if (trace_run) {
      trace_run->writer_skip = _launch_session ? "ai_optimizer_disabled" : "no_launch_session";
    }
    if (trace_run) {
      vrr_trace::record_host_history_run(*trace_run);
    }

    if (!_app.state_cmds.empty()) {
      auto exec_thread = std::thread([cmd_list = _app.state_cmds, app_working_dir = _app.working_dir, _env = _env]() mutable {
        _env["POLARIS_APP_STATUS"] = "PAUSING";

        std::error_code ec;
        auto _state_pause_it = std::begin(cmd_list);

        for (; _state_pause_it != std::end(cmd_list); ++_state_pause_it) {
          auto &cmd = *_state_pause_it;

          // Skip empty commands
          if (cmd.undo_cmd.empty()) {
            continue;
          }

          boost::filesystem::path working_dir = app_working_dir.empty() ?
                                                  find_working_directory(cmd.undo_cmd, _env) :
                                                  boost::filesystem::path(app_working_dir);
          BOOST_LOG(info) << "Executing Pause Cmd: ["sv << cmd.undo_cmd << "] elevated: " << cmd.elevated;
          auto child = platf::run_command(cmd.elevated, true, cmd.undo_cmd, working_dir, _env, nullptr, ec, nullptr);

          if (ec) {
            BOOST_LOG(error) << "Couldn't run ["sv << cmd.undo_cmd << "]: System: "sv << ec.message();
            break;
          }

          // Unbounded on purpose: this loop runs on a detached thread that
          // holds no lock, so a long-running pause command blocks nothing.
          child.wait();

          auto ret = child.exit_code();
          if (ret != 0 && ec != std::errc::permission_denied) {
            BOOST_LOG(error) << '[' << cmd.undo_cmd << "] failed with code ["sv << ret << ']';
            break;
          }
        }
      });

      exec_thread.detach();
    }

#if defined POLARIS_TRAY && POLARIS_TRAY >= 1
    system_tray::update_tray_pausing(proc::proc.get_last_run_app_name());
#endif
  }

  void proc_t::terminate(bool immediate, bool needs_refresh) {
    stop(immediate, needs_refresh, false);
  }

  void proc_t::end_session(bool immediate, bool needs_refresh) {
    stop(immediate, needs_refresh, true);
  }

  void proc_t::end_session_and_retire_owned_media() {
    stop(false, true, true, true);
  }

  void proc_t::stop(bool immediate, bool needs_refresh, bool ends_session, bool retire_owned_media) {
    bool stop_admitted = false;
#ifdef __linux__
    std::shared_ptr<const char> capture_owner;
    session_media::pending_start_cancel_owner_t pending_cancel;
    bool deferral_owned = false;
    const auto release_deferral = [&]() {
      if (!deferral_owned) return;
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      if (sync.console_cleanup_owner == &stop_admitted) sync.console_cleanup_owner = nullptr;
      deferral_owned = false;
    };
#endif
    // This guard exists before admission, including a throwing cancellation callback. Remove the
    // metadata deferral before reopening admission, without nesting the metadata and gate locks.
    auto release_stop = util::fail_guard([&]() {
#ifdef __linux__
      release_deferral();
      pending_cancel = {};
#endif
      if (stop_admitted) _session_lifecycle_gate->finish_stop();
    });
    if (!_session_lifecycle_gate->begin_stop([&]() {
#ifdef __linux__
          // begin_stop has closed admission and released its mutex before this callback. Install
          // the scoped deferral before waiting for any admitted launch or media setup to finish.
          // If cancellation throws, remove it before begin_stop releases its admission claim.
          auto failed_cancel = util::fail_guard([&]() { release_deferral(); });
          if (retire_owned_media) {
            auto &sync = session_lifecycle_sync();
            std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
            sync.console_cleanup_owner = &stop_admitted;
            deferral_owned = true;
          }
          // Admission publishes its owner under the gate lock. Read it after
          // stop closes admission, then cancel before waiting for the launch.
          capture_owner = session_lifecycle_sync().capture_owner.load();
          pending_cancel = session_media::cancel_pending_starts(capture_owner.get());
          failed_cancel.disable();
#endif
        })) {
      return;
    }
    stop_admitted = true;
    // Marked only once this stop owns the gate. A request that lost the race to another stop
    // returned above, and neither marks nor clears that other stop.
    std::optional<session_end_request_scope_t> ending;
    if (ends_session) {
      ending.emplace(session_lifecycle_sync().stop_ends_session);
    }
#ifdef POLARIS_TESTS
    std::function<void()> before_media;
    {
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      before_media = _stop_before_media_observer_for_tests;
    }
    if (before_media) before_media();
#endif
    std::function<bool(const rtsp_stream::launch_session_t &)> prepared_matches;
#ifdef __linux__
    if (retire_owned_media) {
      std::string owner, token;
      std::optional<std::uint64_t> generation;
      bool owns_transition = false;
      {
        auto &sync = session_lifecycle_sync();
        std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
        // Only the launch that owns a Game Mode transition needs this ordering. Freeze its
        // admitted identity before teardown clears it; a display/app label is never authority.
        owns_transition = _prelaunch_transition_generation != 0;
        if (owns_transition && _launch_session &&
            !_launch_session->worker_connection_requirement()->load()) {
          owner = _launch_session->unique_id;
          token = _launch_session->session_token;
          generation = _launch_session->lifecycle_generation;
        }
      }
      // The prepared request may be a different Resume/Watch object from _launch_session. Apply
      // the same frozen authority when terminate_impl retires preparation, including refusal when
      // the owner tuple is incomplete. Clearing a weak metadata reference never cancels RTSP.
      // An ordinary Console Close has no return transition: retain its existing cancellation
      // so a stale published request cannot block the next launch after stop advances the gate.
      if (owns_transition) {
        prepared_matches = [owner, token, generation](const rtsp_stream::launch_session_t &pending) {
          return !owner.empty() && !token.empty() && generation &&
            !pending.worker_connection_requirement()->load() && pending.unique_id == owner &&
            pending.session_token == token && pending.lifecycle_generation == generation;
        };
      }
      // Stop admission already fences every host launch/SETUP. Claim matching ordinary host
      // media before the one-shot restore, but join it with no process metadata lock held.
      // Unbound, foreign or independent-worker media stays visible to the restore refusal.
      if (!owner.empty() && !token.empty() && generation) {
        rtsp_stream::terminate_owned_host_sessions(owner, token, *generation);
      }
    }
#else
    (void) retire_owned_media;
#endif
    terminate_impl(immediate, needs_refresh, prepared_matches);
  }

  bool proc_t::terminate_if(
      const std::function<bool()> &condition,
      const std::function<void()> &before_terminate) {
    if (!_session_lifecycle_gate->begin_stop_if(condition)) {
      return false;
    }
    bool committed = false;
    auto release_stop = util::fail_guard([this, &committed]() {
      _session_lifecycle_gate->finish_stop(committed);
    });
    if (before_terminate) {
      before_terminate();
    }
    terminate_impl(false, true);
    committed = true;
    return true;
  }

  bool proc_t::terminate_abandoned_desktop_takeover(
      std::string_view session_token) {
#ifdef __linux__
    if (session_token.empty()) {
      return false;
    }
    const auto expected_token = std::string {session_token};
    const auto abandoned_generation_is_current = [this, expected_token]() {
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      const auto rtsp_snapshot = rtsp_stream::session_snapshot({});
      return rtsp_snapshot.active_sessions == 0 &&
             rtsp_snapshot.pending_sessions == 0 &&
             _launch_session &&
             crypto::constant_time_equals(
               _launch_session->session_token,
               expected_token
             ) &&
             _launch_session->expected_stream_mode ==
               stream_display_policy::k_desktop_takeover;
    };
    const bool terminated = terminate_if(
      abandoned_generation_is_current,
      []() {
        BOOST_LOG(warning) << "Desktop Takeover launch was abandoned before streaming; restoring the physical desktop"sv;
        confighttp::set_session_state(confighttp::session_state_e::tearing_down);
        confighttp::emit_session_event("stream_start_abandoned", "Desktop Takeover launch was abandoned");
      }
    );
    if (terminated) {
      confighttp::set_session_state(confighttp::session_state_e::idle);
      confighttp::emit_session_event("stream_ended", "Desktop Takeover launch was abandoned");
    }
    return terminated;
#else
    (void) session_token;
    return false;
#endif
  }

  void proc_t::terminate_from_admitted_launch() {
    if (!_session_lifecycle_gate->transition_launch_to_stop()) {
      return;
    }
    auto release_stop = util::fail_guard([this]() {
      _session_lifecycle_gate->finish_stop();
    });
    // The terminate app is a client quitting what it started.
    const session_end_request_scope_t ending {session_lifecycle_sync().stop_ends_session};
    terminate_impl(false, true);
  }

#ifdef __linux__
  bool proc_t::retry_retained_steam_shutdown() {
    if (!_retained_steam_shutdown) {
      return true;
    }

    // A claim kept from before the host went into Game Mode names a Steam that is gone. The one
    // listening now is the session, and nothing closes that.
    if (platf::game_mode_host::session_live()) {
      BOOST_LOG(info) << "process: dropping a retained Steam shutdown because the running Steam is Steam Game Mode on this host"sv;
      _retained_steam_shutdown.reset();
      return true;
    }

    bool dispatch_attempted = false;
    const auto command = _retained_steam_shutdown->command;
    const bool complete = resolve_retained_steam_shutdown_claim(
      _retained_steam_shutdown,
      [](const std::string &pipe_path) {
        return steam_instance_pipe_listener_active(pipe_path);
      },
      [](const std::string &remote_path) {
        std::error_code path_ec;
        const bool available = std::filesystem::is_regular_file(remote_path, path_ec) &&
                               !path_ec &&
                               access(remote_path.c_str(), X_OK) == 0;
        if (!available) {
          BOOST_LOG(error) << "process: Steam singleton is active but the no-launch remote client is unavailable; retaining shutdown claim"sv;
        }
        return available;
      },
      [this, &dispatch_attempted](const retained_steam_shutdown_t &claim) {
        dispatch_attempted = true;
        BOOST_LOG(info) << "Forwarding retained Steam shutdown without bootstrap via ["sv
                        << claim.remote_path << " -shutdown]"sv;
        std::error_code dispatch_ec;
        auto working_dir = boost::filesystem::path(claim.working_dir);
        auto child = run_steam_remote_shutdown_without_launch(
          claim.remote_path,
          working_dir,
          claim.env,
          _pipe.get(),
          dispatch_ec
        );
        if (dispatch_ec) {
          BOOST_LOG(error) << "process: no-launch Steam shutdown dispatch failed; retaining shutdown claim: "sv
                           << dispatch_ec.message();
          return steam_remote_shutdown_dispatch_result_t {.launch_error = true};
        }

        const bool timed_out = wait_for_configured_command(
          child,
          claim.remote_path + " -shutdown",
          claim.timeout
        );
        if (timed_out) {
          BOOST_LOG(error) << "process: no-launch Steam shutdown dispatch timed out; retaining shutdown claim"sv;
        }
        return steam_remote_shutdown_dispatch_result_t {
          .timed_out = timed_out,
          .exit_code = child.exit_code(),
        };
      },
      [](const std::string &pipe_path) {
        const bool released = wait_for_desktop_steam_quiescence(
          []() {
            return false;
          },
          [&pipe_path]() {
            return steam_instance_singleton_released(pipe_path);
          },
          []() {
            return steam_shutdown_clock_t::now();
          },
          [](steam_shutdown_clock_t::duration duration) {
            std::this_thread::sleep_for(duration);
          },
          private_steam_native_shutdown_timeout,
          100ms
        );
        if (!released) {
          BOOST_LOG(error) << "process: Steam singleton retained its FIFO after no-launch shutdown; retaining shutdown claim"sv;
        }
        return released;
      }
    );

    if (complete) {
      BOOST_LOG(info) << (dispatch_attempted ?
                            "process: retained Steam shutdown completed"sv :
                            "process: retained Steam shutdown target is already absent"sv)
                      << " ["sv << command << ']';
    }
    return complete;
  }

  bool proc_t::request_session_owned_steam_graceful_shutdown_before_cage_stop() {
    std::optional<std::string> session_home;
    if (const auto home = _env.find("HOME"); home != _env.end() && !home->to_string().empty()) {
      session_home = home->to_string();
    }
    const auto account_home = account_home_directory();
    const auto pipe_path = steam_instance_pipe_path(
      session_home,
      account_home.empty() ? std::nullopt : std::optional<std::string> {account_home}
    );
    if (!pipe_path || !steam_instance_pipe_listener_active(*pipe_path)) {
      BOOST_LOG(warning) << "process: exact private Steam FIFO listener is unavailable; refusing native shutdown request"sv;
      return false;
    }

    const auto command = canonical_steam_shutdown_command(steam_launch_reference_command(_app));
    BOOST_LOG(info) << "process: dispatching session-environment Steam native shutdown request ["sv << command << ']';
    try {
      boost::system::error_code ec;
      boost::filesystem::path working_dir {};
      auto child = platf::run_command(false, true, command, working_dir, _env, nullptr, ec, nullptr);
      if (ec) {
        BOOST_LOG(warning) << "process: session-environment Steam native shutdown command failed: "sv << ec.message();
        return false;
      }
      child.detach();
      return true;
    } catch (const std::exception &e) {
      BOOST_LOG(warning) << "process: session-environment Steam native shutdown command threw: "sv << e.what();
      return false;
    }
  }

  bool proc_t::terminate_session_owned_steam_before_cage_stop() {
    return terminate_session_owned_steam_before_cage_stop_impl(
      _app,
      _session_used_cage_compositor,
      _session_instance_id,
      _env,
      [this]() {
        return request_session_owned_steam_graceful_shutdown_before_cage_stop();
      },
      [this](pid_t app_root_pid) {
        return request_private_steam_app_window_close(app_root_pid);
      }
    );
  }

  int proc_t::request_private_steam_app_window_close(pid_t app_root_pid) const {
    // Only this session's own labwc, whose Xwayland the app's windows live on. A Gamescope runtime has
    // no display here to ask on, and its app is asked with SIGTERM instead.
    const auto in_app_lineage = [app_root_pid](std::uint32_t pid) {
      // The process each window names, checked against the app's lineage, so Steam's windows in the
      // same session are never among those asked. X-Resource names it as a host pid; a window's own
      // _NET_WM_PID is one too for a game outside any pid namespace, as a Steam game is.
      const auto window_pid = static_cast<pid_t>(pid);
      if (window_pid == app_root_pid) {
        return true;
      }
      const auto descends = proc_pid_descends_from(window_pid, app_root_pid);
      return descends && *descends;
    };
    return request_private_app_window_close(
             _session_instance_id,
             {in_app_lineage, {}},
             private_steam_app_close_request_timeout
    )
      .windows_asked;
  }

  bool proc_t::cleanup_tracked_detached_children_after_launch_failure() {
    const auto graceful_timeout = std::min(_app.exit_timeout, 1s);
    const bool terminated = terminate_pidfds(
      _detached_child_pidfds,
      graceful_timeout,
      2s,
      "partial detached-only launch"sv
    );
    const bool reaped = reap_tracked_detached_children(
      _detached_child_pidfds,
      "partial detached-only launch"sv,
      true
    );
    const bool complete = terminated && reaped && _detached_child_pidfds.empty();
    if (!complete) {
      _detached_child_authority_complete = false;
      _exact_generation_cleanup_complete = false;
      BOOST_LOG(error) << "process: retained detached child cleanup incomplete after partial launch failure"sv;
    }
    return complete;
  }

  // Runs in terminate_impl after the Steam lane and before the generation cleanup, which stops the
  // compositor. Every app of a private labwc session is stopped the way a player would stop it, while
  // the compositor it draws on is still up. A Steam context's game was just stopped by the Steam lane,
  // so this normally finds nothing there.
  void proc_t::stop_private_session_apps_before_compositor(bool immediate) {
    _private_apps_stopped_before_compositor = false;
    if (!_session_used_cage_compositor || _session_used_gamescope_runtime || _session_instance_id.empty()) {
      return;
    }
    if (!stream_runtime::labwc::is_running() || stream_runtime::labwc::session_instance_id() != _session_instance_id) {
      BOOST_LOG(info) << "process: private app stop: this session's compositor has already stopped; nothing to stop ahead of it"sv;
      return;
    }
    const auto supervisor_pid = stream_runtime::labwc::pid();
    const auto supervisor_start = supervisor_pid > 1 ? proc_start_time_ticks(supervisor_pid) : std::nullopt;
    if (!supervisor_start) {
      BOOST_LOG(warning) << "process: private app stop: the compositor supervisor could not be read; leaving the apps to the exact sweep"sv;
      return;
    }

    private_app_stop_request_t request;
    request.session_instance_id = _session_instance_id;
    request.supervisor = {supervisor_pid, *supervisor_start};
    request.exit_timeout = _app.exit_timeout;
    request.immediate = immediate;
    request.steam_context = context_uses_steam(_app);
    request.runtime_dir = private_session_runtime_dir();
    if (_epic_private_requested) {
      // #582: an outside process handed this token is not the private Epic session's.
      request.session_cgroup = epic_private_session_cgroup();
      request.held_image = _epic_private_held_image;
    }
    if (auto app_id = private_session_attach::flatpak_run_app_id(_app.cmd)) {
      request.launched_app_ids.push_back(std::move(*app_id));
    }
    for (const auto &command : _app.detached) {
      if (auto app_id = private_session_attach::flatpak_run_app_id(command)) {
        request.launched_app_ids.push_back(std::move(*app_id));
      }
    }
    const auto session_instance_id = _session_instance_id;
    request.request_close = [session_instance_id](private_session_attach::window_owner_test_t owners, std::chrono::milliseconds timeout) {
      return request_private_app_window_close(session_instance_id, std::move(owners), timeout);
    };
    (void) stop_private_session_apps(request);
    _private_apps_stopped_before_compositor = true;
  }

  void proc_t::finalize_isolated_session_runtime(bool runtime_was_stopped_externally) {
    // Runtime selection is immutable launch-generation state. Mutable config
    // may already have been restored by the time retained cleanup runs, so it
    // cannot safely choose which singleton owns teardown.
    if (_session_used_gamescope_runtime) {
      auto *gamescope_runtime = stream_runtime::acquire(
        stream_path::runtime_kind_e::GAMESCOPE
      );
      if (!gamescope_runtime) {
        BOOST_LOG(error) << "process: Gamescope launch generation has no runtime owner; refusing fallback teardown"sv;
        return;
      }
      // Owned runtimes drain through their pidfd/marker authority. Attached
      // idle runtimes detach here without signaling their external owner.
      gamescope_runtime->stop();
      return;
    }

    if (runtime_was_stopped_externally) {
      stream_runtime::labwc::reset_after_external_stop();
    }
    else {
      stream_runtime::labwc::stop();
    }
  }

  void proc_t::terminate_isolated_session_generation() {
    if (_app.source == "epic_launcher" && !_epic_private_requested) {
      // URI forwarding is not game ownership. Epic's only closing authority is the
      // explicitly adopted pidfd; never enter generic generation/group escalation.
      _session_instance_id.clear();
      _exact_generation_cleanup_complete = true;
      return;
    }
    // Whether this teardown's private app phase ran, read once so no later cleanup reuses it.
    const bool apps_stopped_first = _private_apps_stopped_before_compositor;
    _private_apps_stopped_before_compositor = false;
    const bool prior_cleanup_complete = _exact_generation_cleanup_complete;
    const bool detached_only = !_app.detached.empty() && _app.cmd.empty();
    // A failed HVD End retains the immutable launch and its pidfds. Its next
    // exact sweep may prove that the earlier unreadable references have gone;
    // a lost direct-child authority claim can never be recovered this way.
    const bool revalidating_retained_host_virtual = _host_virtual_cleanup_pending &&
      !_session_used_cage_compositor && !_session_used_gamescope_runtime && detached_only &&
      !_session_instance_id.empty() && _detached_child_authority_complete &&
      linux_vdisplay && _launch_session &&
      _launch_session->expected_stream_mode == stream_display_policy::k_host_virtual_display;
    const bool exact_cleanup_required = isolated_session_requires_exact_generation_cleanup(
      _session_used_cage_compositor,
      !_app.detached.empty(),
      !_app.cmd.empty()
    );
    if (!exact_cleanup_required) {
      return;
    }

    // A private labwc session's apps were stopped before this, in order and while the compositor
    // was still up (stop_private_session_apps_before_compositor). The compositor stops now, first,
    // and the exact sweep after it is the check that nothing of the generation is left rather than
    // what ends the app. The sweep used to come first, and its SIGTERM reached labwc, its supervisor
    // and Xwayland, which carry the session token too, in the same instant as the app, so an app
    // lost its display as it was asked to quit.
    const bool compositor_stopped_first = isolated_session_stops_compositor_before_sweep(
      _session_used_cage_compositor,
      _session_used_gamescope_runtime
    );
    if (compositor_stopped_first) {
      finalize_isolated_session_runtime(false);
    }

    const auto reason = compositor_stopped_first      ? "after the private app stop and the compositor stop"sv :
                        _session_used_cage_compositor ? "after private Steam pre-cage termination"sv :
                                                        "during non-cage detached-only shutdown"sv;
    // The app's Exit Timeout is the grace the first SIGTERM gets, floored at the two seconds
    // this path always allowed and capped so a stuck process cannot hold End Session for long.
    // After the private app phase, which gave the app that time while its display was up, the
    // check gets two seconds.
    const auto graceful_timeout = isolated_session_sweep_grace(
      compositor_stopped_first,
      apps_stopped_first,
      std::chrono::seconds(_app.exit_timeout)
    );
    isolated_sweep_report_t sweep;
    // A private Epic session's token counts only inside its own cgroup; every other session keeps
    // the token alone, as before.
    const bool isolated_cleanup_complete = terminate_isolated_session_processes(
      _session_instance_id,
      reason,
      (!_session_used_cage_compositor && detached_only) ? &_detached_child_pidfds : nullptr,
      graceful_timeout,
      &sweep,
      _epic_private_requested ? std::make_optional(epic_private_session_cgroup()) : std::nullopt
    );
    const bool detached_authority_complete =
      _session_used_cage_compositor || !detached_only || _detached_child_authority_complete;
    if (revalidating_retained_host_virtual) {
      // Only this retained HVD generation can replace its earlier incomplete
      // capture with a fresh capture/signal/reap proof. Unknown environment,
      // namespace/ancestry or PID identity still make the actual sweep fail.
      _exact_generation_cleanup_complete = isolated_cleanup_complete && detached_authority_complete;
    } else {
      // Every other teardown keeps the prior fail-closed accumulation policy.
      _exact_generation_cleanup_complete = prior_cleanup_complete &&
                                           isolated_cleanup_complete &&
                                           detached_authority_complete;
    }

    if (!_session_used_cage_compositor) {
      if (!_exact_generation_cleanup_complete) {
        BOOST_LOG(error) << "process: retaining immutable detached-only generation after incomplete exact cleanup"sv;
      }
      return;
    }

    if (compositor_stopped_first) {
      // Anything the sweep had to signal was still running when the compositor went, which is what
      // ended it; the last session's app_stop says so.
      stream_stats::record_app_stop_check(
        sweep.capture_complete,
        sweep.unattributed,
        sweep.terminated_any || sweep.sandboxes_remained
      );
      if (!_exact_generation_cleanup_complete) {
        BOOST_LOG(error) << "process: retaining immutable cage generation after its compositor stopped, because exact-generation cleanup was incomplete"sv;
      }
      return;
    }

    if (isolated_session_cleanup_resets_router(
          _session_used_cage_compositor,
          !_session_instance_id.empty(),
          _exact_generation_cleanup_complete
        )) {
      finalize_isolated_session_runtime(true);
    } else {
      BOOST_LOG(error) << "process: retaining immutable cage generation because exact-generation cleanup was incomplete"sv;
      // The generation stays retained for whatever the snapshot could not
      // attribute — that caution is what the next launch's re-validation is
      // for. It is no reason to leave the session cage running: the cage
      // supervisor is polaris's own pidfd-bound child, always provable, and
      // with the session over an unstopped cage is just an orphan compositor
      // spinning next to a never-reaped supervisor zombie (observed live
      // 2026-08-10: End Session left labwc rendering shader errors and its
      // supervisor defunct until a service restart). stop() force-stops and
      // reaps the supervisor's private group, and fails closed on its own
      // ownership proof, so it cannot touch anything this session did not
      // spawn.
      finalize_isolated_session_runtime(false);
    }
  }

  void proc_t::finish_isolated_session_generation_cleanup() {
    const bool retained_incomplete_generation =
      !_exact_generation_cleanup_complete && !_session_instance_id.empty();
    const bool exact_cleanup_required =
      retained_incomplete_generation ||
      isolated_session_requires_exact_generation_cleanup(
        _session_used_cage_compositor,
        !_app.detached.empty(),
        !_app.cmd.empty()
      );
    if (isolated_session_cleanup_clears_state(
          exact_cleanup_required,
          !_session_instance_id.empty(),
          _exact_generation_cleanup_complete
        )) {
      _session_instance_id.clear();
      _session_used_cage_compositor = false;
      _session_used_gamescope_runtime = false;
      return;
    }
    // Gamescope attach does not own idle gamescope. Incomplete pidfd ancestry
    // after cancel must not retain cage generation and refuse every later launch
    // until polaris is restarted ("refusing launch while incompletely cleaned").
    if (_session_used_gamescope_runtime && !_session_instance_id.empty()) {
      BOOST_LOG(warning)
        << "process: forcing clear of incomplete gamescope attach generation to unblock next launch"sv;
      (void) terminate_isolated_session_processes(
        _session_instance_id,
        "forced clear after incomplete gamescope attach"sv
      );
      _session_instance_id.clear();
      _session_used_cage_compositor = false;
      _session_used_gamescope_runtime = false;
      _exact_generation_cleanup_complete = true;
    }
  }

#endif

  void proc_t::terminate_impl(bool immediate, bool needs_refresh,
                            const std::function<bool(const rtsp_stream::launch_session_t &)> &prepared_matches) {
    // Any committed teardown retires a paused-session timeout. Without this,
    // an explicit End session can finish before the detached timeout wakes and
    // the stale timer would enter a second stop transaction.
    stream::session::cancel_disconnect_resume_timeout();
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    publish_host_ending_stream_if_needed(std::exchange(_host_end_reason, {}));
    // Retirement can race HTTP publication. Cancel the exact prepared request
    // (which may be a distinct Resume object) before clearing its app record.
    // RTSP handoff/start already share this atomic state, without lock nesting.
    if (auto pending_launch = sync.capture_launch.lock()) {
      // Native/legacy callers retain their existing cancellation. Console Close filters this
      // otherwise unqualified reference just as it filters selected RTSP retirement.
      if (!prepared_matches || prepared_matches(*pending_launch)) pending_launch->cancel_for_timeout();
    }
    sync.capture_launch.reset();
    if (_retained_gamepad) _retained_gamepad->retire();
    std::error_code ec;
    placebo = false;

    // Function-scoped so the Linux media fence outlives undo cmds. Nesting the
    // fence in an early #ifdef block used to drop it before
    // polaris-gamescope-session stop, and the video path reopened portal against
    // a dying gamescope-0 (Response code 2).
    struct media_stop_fence_holder_t {
#ifdef __linux__
      session_media::teardown_owner_t fence;
#endif
    } media_stop;

#ifdef __linux__
    // Single media owner: signal → portal release → bounded front-end wait →
    // terminal ownership fence. Nested kill only after every owned cleanup exits.
    media_stop.fence = session_media::prepare_for_stop();
    stop_steam_big_picture_input_guard();

    const bool purposeful_epic_end = sync.stop_ends_session.load() && !daemon_shutdown_requested();
    const auto epic_end_deadline = std::chrono::steady_clock::now() + 5s;
    if (_epic_private_requested && purposeful_epic_end) {
      // End is also a lazy observation opportunity. Only a game born inside the
      // original request window can qualify; a retired grant never retargets.
      const auto observed = retain_epic_private_game();
      if (!observed.available) {
        BOOST_LOG(warning) << "Epic Private Stream: requested-game graceful closure is unconfirmed; ending only the owned private session, without selecting another game"sv;
        confighttp::emit_session_event("warning", "The requested game could not be verified. End will close the whole private session, including Epic and additional in-session games; exact-game graceful closure is unconfirmed.");
      }
    }
    if (_epic_grant) {
      // Replacement, daemon shutdown and incidental cleanup only release consent. A purposeful
      // End may request SIGTERM through the retained exact pidfd, with no escalation or retarget.
      if (purposeful_epic_end) {
        const auto close_timeout = _epic_private_requested ?
          std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(epic_end_deadline - std::chrono::steady_clock::now()), 0ms, 5000ms) : 5000ms;
        const auto result = platf::epic::ask_to_close(*_epic_grant, close_timeout);
        if (!result.closed) {
          if (_epic_private_requested) {
            BOOST_LOG(warning) << "Epic Private Stream: exact-game exit was not confirmed; ordinary owned-session teardown follows, not a graceful-close guarantee"sv;
            confighttp::emit_session_event("warning", "The requested game's graceful exit was not confirmed. The owned private session will now end, including Epic and additional in-session games.");
          } else {
            BOOST_LOG(warning) << "Epic Preview: game exit was not confirmed; close it on the host. No broader termination was attempted."sv;
            confighttp::emit_session_event("warning", "Epic game exit was not confirmed. The stream ended; close the game on the host.");
          }
        } else if (_epic_private_requested) {
          // Share the existing five-second Epic close budget. This is only an
          // allowed bounded grace period; there is no Epic cloud-state reader.
          const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(epic_end_deadline - std::chrono::steady_clock::now());
          if (remaining > 0ms) {
            BOOST_LOG(info) << "Epic Private Stream: exact game exited; allowing bounded launcher grace before session teardown, cloud-sync state unknown"sv;
            std::this_thread::sleep_for(std::min(2000ms, remaining));
          }
        }
      }
      _epic_grant.reset();
    }
    _epic_grant_revision.clear();
    _epic_title.reset();

    // Gamescope Steam/pressure-vessel may strip POLARIS_SESSION_INSTANCE_ID.
    // Freeze and capture the full ancestry closure while its exact credentialed
    // roots are still alive, then terminate only that immutable closure.
    if (_session_used_cage_compositor && !immediate && _session_used_gamescope_runtime) {
      const bool attached_cleanup_complete =
        terminate_gamescope_attached_session_clients(
          steam_appid_for_context(_app),
          _session_instance_id
        );
      _exact_generation_cleanup_complete =
        _exact_generation_cleanup_complete && attached_cleanup_complete;
      if (!attached_cleanup_complete) {
        // Do not return: owner cancel already answered Moonlight. Aborting here
        // left had_app=true forever (attach Steam bwrap under polaris SID failed
        // the private-session check) so quit looked broken. Fall through so
        // Steam/undo can still clear the resumable session.
        BOOST_LOG(error) << "process: refusing all later teardown because exact Gamescope ancestry closure was incomplete"sv;
        BOOST_LOG(warning) << "process: continuing Steam/undo teardown after incomplete Gamescope ancestry closure"sv;
      }
    }

    // Preserve exact-generation roots until the Gamescope ancestry closure is
    // frozen. Steam cleanup may otherwise destroy the authority needed to prove
    // stripped pressure-vessel descendants.
    if (!immediate) {
      terminate_session_owned_steam_before_cage_stop();
    }
    stop_private_session_apps_before_compositor(immediate);

    if ((_keep_desktop_steam || _desktop_steam_preexisting) && !close_desktop_title()) {
      _host_virtual_cleanup_pending = true;
      BOOST_LOG(error) << "process: retaining desktop stream because its Steam title has not closed"sv;
      return;
    }

    // The immutable launch generation, not mutable config, owns this cleanup.
    // Keep exact-generation ancestors alive while proving pressure-vessel client
    // ancestry above, then terminate every exact-generation process via pidfds.
    terminate_isolated_session_generation();
    _epic_private_session.reset();
    _epic_private_request_ticks = 0;
    _epic_private_birth_upper_ticks = 0;
    _epic_private_held_image.reset();
    // An incomplete private cleanup still owns its generation. Do not let a later
    // teardown mistake that retained generation for the unmanaged Mirror exception.
    _epic_private_requested = _epic_private_requested && !_session_instance_id.empty();
    _epic_private_grant_retired = _epic_private_requested;

    if (_retained_steam_shutdown && !retry_retained_steam_shutdown()) {
      BOOST_LOG(error) << "process: retained Steam singleton shutdown remains incomplete"sv;
    }

    const bool owns_host_virtual_output = linux_vdisplay &&
      _launch_session && _launch_session->expected_stream_mode == stream_display_policy::k_host_virtual_display;
    if (owns_host_virtual_output &&
        (!_exact_generation_cleanup_complete || _retained_steam_shutdown)) {
      // Losing the output before this generation is drained moves a surviving
      // game onto the physical desktop. Keep its app, owner, child environment,
      // prep undo cursor and output together; the same owner can retry End.
      _host_virtual_cleanup_pending = true;
      BOOST_LOG(error) << "process: retaining Host Virtual Display and launch owner because exact cleanup remains incomplete"sv;
      return;
    }
    _host_virtual_cleanup_pending = false;

    if (isolated_session_uses_legacy_group_termination(
          _session_used_cage_compositor,
          immediate
        )) {
      terminate_process_group(_process, _process_group, _app.exit_timeout);
    }

    if (isolated_session_detaches_legacy_handles(_session_used_cage_compositor)) {
      // Boost.Process child/group destructors signal attached processes. The
      // exact pidfd path above is the only signaling authority for cage-owned
      // sessions, so detach legacy bookkeeping before resetting its handles.
      if (_process.joinable()) {
        _process.detach();
      }
      if (_process_group.joinable()) {
        _process_group.detach();
      }
    }
#else
    if (!immediate) {
      terminate_process_group(_process, _process_group, _app.exit_timeout);
    }
#endif
    _process = boost::process::v1::child();
    _process_group = boost::process::v1::group();

    _env["POLARIS_APP_STATUS"] = "TERMINATING";

    // Clean up per-app env vars so they don't leak to the next session
    for (const auto &[key, val] : _app.env_vars) {
      platf::unset_env(key);
    }
    for (const auto &key : _session_env_keys) {
      // Parent state must not leak, but preserve the immutable child environment
      // until prep undo completes. polaris-gamescope-session stop consumes the
      // exact session credential to avoid targeting desktop Steam.
      platf::unset_env(key);
    }
    _audio_context = {};

#ifdef __linux__
    // Nested prep undoes via polaris-gamescope-session stop (kills Steam). Bare
    // steam -shutdown first would boot a headless client without DISPLAY.
    const bool gamescope_session_stop_undo = std::any_of(
      _app_prep_begin,
      _app_prep_it,
      [](const cmd_t &cmd) {
        return !cmd.undo_cmd.empty() && command_uses_polaris_gamescope_session(cmd.undo_cmd);
      }
    );

    // One reading for the whole teardown, so its decisions agree with each other.
    const bool game_mode_live = platf::game_mode_host::session_live();
    // A stream that started in Game Mode handed its title to the session's Steam and opened none of
    // its own. If the host has gone back to the desktop since, the Steam there is not this
    // stream's to stop either.
    const bool steam_is_not_this_streams = game_mode_live || _session_started_in_game_mode;
    const bool session_ended_on_request =
      session_lifecycle_sync().stop_ends_session.load() && !daemon_shutdown_requested();

    if (should_close_game_mode_title(_game_mode_launched_appid, game_mode_live, session_ended_on_request)) {
      const auto closed = platf::steam_title::ask_to_close(_game_mode_launched_appid);
      if (closed.asked > 0) {
        BOOST_LOG(info) << "game_mode: asked ["sv << _app.name << "] to close, the title this stream opened in Game Mode (processes asked: "sv
                        << closed.asked << "); Steam stays as it is"sv;
      } else if (closed.was_running) {
        BOOST_LOG(warning) << "game_mode: ["sv << _app.name << "] is still open in Game Mode and could not be asked to close; quit it on the device"sv;
      }
    }
    _game_mode_launched_appid.clear();
    _session_started_in_game_mode = false;
#endif

    for (; _app_prep_it != _app_prep_begin; --_app_prep_it) {
      auto &cmd = *(_app_prep_it - 1);

      if (cmd.undo_cmd.empty()) {
        continue;
      }

      if (daemon_shutdown_requested() && command_contains_steam_big_picture_close(cmd.undo_cmd)) {
        BOOST_LOG(info) << "Skipping Steam Big Picture undo command during daemon shutdown ["sv
                        << cmd.undo_cmd << ']';
        continue;
      }

#ifdef __linux__
      if (should_skip_steam_stop_undo_in_game_mode(cmd, steam_is_not_this_streams)) {
        BOOST_LOG(info) << "Skipping Steam stop undo because this stream ran in Steam Game Mode, whose Steam is the session and opened for no stream ["sv
                        << cmd.undo_cmd << ']';
        continue;
      }

      if (should_skip_steam_shutdown_undo_after_cage_cleanup(
            cmd,
            _session_used_cage_compositor
          )) {
        BOOST_LOG(info) << "Skipping Steam shutdown undo after isolated cage Steam cleanup ["sv
                        << cmd.undo_cmd << ']';
        continue;
      }

      if (gamescope_session_stop_undo && command_requests_steam_shutdown(cmd.undo_cmd)) {
        BOOST_LOG(info) << "Skipping Steam -shutdown undo; polaris-gamescope-session stop owns nested Steam cleanup ["sv
                        << cmd.undo_cmd << ']';
        continue;
      }

      if ((_keep_desktop_steam || _desktop_steam_preexisting) && cmd.managed_steam_cleanup) {
        BOOST_LOG(info) << "process: keeping desktop Steam after End Session (keep policy or preexisting client)"sv;
        continue;
      }

      if (should_forward_steam_shutdown_undo_without_launch(
            _app,
            cmd,
            _session_used_cage_compositor
          )) {
        std::optional<std::string> session_home;
        if (const auto home = _env.find("HOME"); home != _env.end() && !home->to_string().empty()) {
          session_home = home->to_string();
        }
        const auto account_home = account_home_directory();
        const auto account_home_value = account_home.empty() ?
          std::nullopt :
          std::optional<std::string> {account_home};
        const auto pipe_path = steam_instance_pipe_path(session_home, account_home_value);

        // No listener means the shutdown goal is already satisfied. Any probe
        // error is reported as active, so it cannot take this success branch.
        if (pipe_path && !steam_instance_pipe_listener_active(*pipe_path)) {
          BOOST_LOG(info) << "Skipping Steam shutdown undo because the exact generation is empty and no singleton listener remains ["sv
                          << cmd.undo_cmd << ']';
          continue;
        }

        const auto remote_path = steam_remote_command_path(session_home, account_home_value);
        const auto shutdown_home = session_home ? session_home : account_home_value;
        auto retained_env = _env;
        if (shutdown_home) {
          retained_env["HOME"] = *shutdown_home;
        }
        _retained_steam_shutdown.emplace(retained_steam_shutdown_t {
          .command = cmd.undo_cmd,
          .pipe_path = pipe_path.value_or(std::string {}),
          .remote_path = remote_path.value_or(std::string {}),
          .working_dir = shutdown_home.value_or(std::string {}),
          .env = std::move(retained_env),
          .timeout = _app.exit_timeout,
        });
        if (!retry_retained_steam_shutdown()) {
          BOOST_LOG(error) << "process: Steam singleton shutdown remains retained for the next stop or launch attempt"sv;
        }
        continue;
      }
#endif

      boost::filesystem::path working_dir = _app.working_dir.empty() ?
                                              find_working_directory(cmd.undo_cmd, _env) :
                                              boost::filesystem::path(_app.working_dir);
      BOOST_LOG(info) << "Executing Undo Cmd: ["sv << cmd.undo_cmd << ']';
#ifdef __linux__
      const bool critical_nested_session_undo = command_uses_polaris_gamescope_session(cmd.undo_cmd);
#else
      const bool critical_nested_session_undo = false;
#endif
      FILE *undo_output = _pipe.get();
#ifdef __linux__
      // Same reasoning as the prep side: session-helper diagnostics are
      // infrastructure logs, not app output. Without this a failed teardown is
      // silent even though a failed startup is not.
      if (critical_nested_session_undo) {
        undo_output = stderr;
      }
#endif
      auto child = platf::run_command(cmd.elevated, true, cmd.undo_cmd, working_dir, _env, undo_output, ec, nullptr);

      if (ec) {
        BOOST_LOG(warning) << "System: "sv << ec.message();
      }

      const auto undo_timeout = critical_nested_session_undo ?
        nested_gamescope_stop_timeout :
        _app.exit_timeout;
      if (critical_nested_session_undo) {
        BOOST_LOG(info) << "session_manager: waiting up to "sv
                        << undo_timeout.count() << "s for nested gamescope teardown"sv;
      }
      const bool undo_timed_out = wait_for_configured_command(child, cmd.undo_cmd, undo_timeout);
      if (undo_timed_out && critical_nested_session_undo) {
        // The stop path is written to fail into a recoverable state, so this is
        // reported rather than escalated: the durable claim files are published
        // before the risky operations precisely so a retry can resume.
        BOOST_LOG(error) << "session_manager: nested gamescope teardown timed out after "sv
                         << undo_timeout.count() << "s; session may need manual recovery"sv;
      }
      auto ret = child.exit_code();

      if (ret != 0) {
        BOOST_LOG(warning) << "Return code ["sv << ret << ']';
      }
    }

    const auto retire_session_environment = [&]() {
      for (const auto &key : _session_env_keys) {
        _env.erase(key);
      }
      _session_env_keys.clear();
    };
#ifdef __linux__
    // Even after the child exits, keep this generation credential until the
    // owned output is verified gone. Output removal may need another End.
    if (!owns_host_virtual_output) {
      retire_session_environment();
      finish_isolated_session_generation_cleanup();
    }

    // A retained HVD handle still owns recovery even if its active bit changed.
    // Disable streaming display only outside that bounded output authority.
    if (!owns_host_virtual_output && (!linux_vdisplay.has_value() || !linux_vdisplay->active)) {
      linux_display::disable_streaming_display();
    }
    // Explicitly drop after undo so portal reconnect cannot race nested stop /
    // idle handoff. (Holder also ends at function exit.)
    media_stop.fence.reset();
#else
    retire_session_environment();
#endif

    _pipe.reset();

    bool has_run = _app_id > 0;

#ifdef _WIN32
    // Revert HDR state
    if (has_run && !mode_changed_display.empty()) {
      auto displayNameW = platf::from_utf8(mode_changed_display);
      if (VDISPLAY::setDisplayHDRByName(displayNameW.c_str(), initial_hdr)) {
        BOOST_LOG(info) << "HDR reverted for display " << mode_changed_display;
      } else {
        BOOST_LOG(info) << "HDR revert failed for display " << mode_changed_display;
      }
    }

    bool used_virtual_display = vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK && _launch_session && _launch_session->virtual_display;
    if (used_virtual_display) {
      if (VDISPLAY::removeVirtualDisplay(_launch_session->display_guid)) {
        BOOST_LOG(info) << "Virtual Display removed successfully";
      } else if (this->virtual_display) {
        BOOST_LOG(warning) << "Virtual Display remove failed";
      } else {
        BOOST_LOG(warning) << "Virtual Display remove failed, but it seems it was not created correctly either.";
      }
    }

    // Only show the Stopped notification if we actually have an app to stop
    // Since terminate() is always run when a new app has started
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
      if (used_virtual_display) {
        display_device::reset_persistence();
      } else {
        display_device::revert_configuration();
      }
#elif __linux__
    bool desktop_takeover_restored = true;
    if (linux_desktop_takeover && linux_desktop_takeover->active) {
      std::string takeover_error;
      desktop_takeover_restored = desktop_takeover::restore(
        *linux_desktop_takeover,
        &takeover_error
      );
      if (desktop_takeover_restored) {
        linux_desktop_takeover.reset();
      } else {
        BOOST_LOG(error) << takeover_error;
      }
    }

    // Destroy Linux virtual display if one was created
    const bool had_linux_vdisplay = linux_vdisplay.has_value();
    if (had_linux_vdisplay && desktop_takeover_restored) {
      const auto destroy_display = [](virtual_display::vdisplay_t &display) {
#ifdef POLARIS_TESTS
        if (host_virtual_shutdown_observer) {
          auto &observer = *host_virtual_shutdown_observer;
          ++observer.destroy_calls;
          int status = 0;
          errno = 0;
          observer.child_reaped_before_destroy =
            waitpid(observer.child_pid, &status, WNOHANG) < 0 && errno == ECHILD;
          if (observer.fail_destroy_remaining > 0) {
            --observer.fail_destroy_remaining;
            return false;
          }
          display.active = false;
          return true;
        }
#endif
        return virtual_display::destroy(display);
      };
      if (destroy_display(*linux_vdisplay)) {
        linux_vdisplay.reset();
        BOOST_LOG(info) << "Linux Virtual Display teardown verified"sv;
      } else {
        BOOST_LOG(error) << "Linux Virtual Display teardown not verified; retaining handle for retry"sv;
      }
    } else if (had_linux_vdisplay) {
      BOOST_LOG(error) << "Linux Virtual Display retained because Desktop Takeover restoration is still pending"sv;
    }

    if (owns_host_virtual_output) {
      if (linux_vdisplay) {
        // A false destroy result retains its handle, even if a backend already
        // changed active. Keep the same owner/context for a removal retry;
        // prep undos already consumed above must not run a second time.
        _host_virtual_cleanup_pending = true;
        BOOST_LOG(error) << "process: retaining Host Virtual Display launch owner because output removal is not verified"sv;
        return;
      }
      retire_session_environment();
      finish_isolated_session_generation_cleanup();
    }

    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
      if (had_linux_vdisplay) {
        if (!linux_vdisplay.has_value()) {
#ifdef POLARIS_TESTS
          if (host_virtual_shutdown_observer) {
            ++host_virtual_shutdown_observer->reset_calls;
          } else
#endif
          display_device::reset_persistence();
        } else {
          BOOST_LOG(error) << "Linux Virtual Display recovery remains pending; skipping unrelated display reconfiguration"sv;
        }
      } else {
#ifdef POLARIS_TESTS
        if (host_virtual_shutdown_observer) {
          ++host_virtual_shutdown_observer->revert_calls;
        } else
#endif
        display_device::revert_configuration();
      }
#else
    if (proc::proc.get_last_run_app_name().length() > 0 && has_run) {
      display_device::revert_configuration();
#endif

#if defined POLARIS_TRAY && POLARIS_TRAY >= 1
      system_tray::update_tray_stopped(proc::proc.get_last_run_app_name());
#endif
    }

    // Load the configured output_name first
    // to prevent the value being write to empty when the initial terminate happens
    if (!has_run && initial_display.empty()) {
      initial_display = config::video.output_name;
    } else {
      // Restore output name to its original value
      config::video.output_name = initial_display;
    }
    if (initial_video_config_saved) {
      config::video.color_range = initial_color_range;
      config::video.nvenc_tune = initial_nvenc_tune;
      const bool encoder_policy_changed = config::video.encoder != initial_encoder;
      config::video.encoder = initial_encoder;
      if (encoder_policy_changed) {
        // The concrete selection belongs to the ended generation. Force the
        // next stream to validate the restored host policy instead of reusing
        // the session encoder as hidden process-wide state.
        video::reset_encoder_probe_state();
      }
    }

    if (initial_linux_display_saved) {
      // Armed when a session mode override or the backend that actually
      // created Host Virtual changed connector/capture authority.
      auto &linux_display = config::video.linux_display;
      linux_display.stream_mode = initial_stream_mode;
      linux_display.private_runtime = initial_private_runtime;
      linux_display.headless_swap_mode = initial_headless_swap_mode;
      linux_display.streaming_output = initial_streaming_output;
      linux_display.primary_output = initial_primary_output;
      linux_display.headless_mode = initial_headless_mode;
      linux_display.use_cage_compositor = initial_use_cage_compositor;
      linux_display.prefer_gpu_native_capture = initial_prefer_gpu_native_capture;
      linux_display.auto_manage_displays = initial_auto_manage_displays;
      config::video.capture = initial_capture;
#ifdef __linux__
      // The capture source selection was re-baked for the session override;
      // re-bake it for the restored host default. Teardown above already ran
      // against the session's effective mode, which is why this sits here.
      platf::reevaluate_capture_sources();
      // The live config is the host default again, so stop holding a copy of it.
      stream_display_policy::forget_host_default();
#endif
    }

#ifdef __linux__
    // Retained teardown above still owns its app. This is the point where
    // End, expiry and app exit retire it under the same lifecycle lock as launch.
    _session_inhibitor.reset();
#endif
    _app_id = -1;
    _app_name.clear();
    _app = {};
    display_name.clear();
    capture_generation = {};
    initial_display.clear();
    initial_color_range = 0;
    initial_nvenc_tune = 0;
    initial_encoder.clear();
    initial_video_config_saved = false;
    initial_stream_mode.clear();
    initial_private_runtime.clear();
    initial_headless_swap_mode.clear();
    initial_streaming_output.clear();
    initial_primary_output.clear();
    initial_capture.clear();
    initial_headless_mode = false;
    initial_use_cage_compositor = false;
    initial_prefer_gpu_native_capture = false;
    initial_auto_manage_displays = false;
    initial_linux_display_saved = false;
    mode_changed_display.clear();
    _launch_session.reset();
    _retained_gamepad.reset();
    sync.metadata_capture_owner = sync.capture_owner.load();
    virtual_display = false;
    allow_client_commands = false;

    if (_saved_input_config) {
      config::input = *_saved_input_config;
      _saved_input_config.reset();
    }

    cursor::set_visible(config::input.mouse_cursor_visible);

    // Publish completion only after every retained cleanup authority is gone.
    bool cleanup_complete = true;
#ifdef __linux__
    cleanup_complete = _session_instance_id.empty() && _detached_child_pidfds.empty() &&
      !_retained_steam_shutdown && !linux_vdisplay &&
      (!linux_desktop_takeover || !linux_desktop_takeover->active);
#endif
    publish_stream_ended_after_terminate_if_needed(has_run, cleanup_complete);

#ifdef __linux__
    // #204: a session that left Game Mode for its launch returns the host only once its cleanup is
    // complete, only on a purposeful end, and only for the generation this session committed. A
    // teardown that retained cleanup above keeps the binding for its retry. Under this lock the
    // coordinator only claims the restore, together with the lifecycle gate's restore fence: a
    // launch already admitted (this teardown may run inside one) refuses the claim, and no launch
    // or RTSP setup of any app is admitted until the worker, acting after this lock is gone, has
    // recorded the outcome and released the fence.
    if (cleanup_complete) {
      if (const auto prelaunch_generation = std::exchange(_prelaunch_transition_generation, 0)) {
        // Shared, so the worker's release cannot outlive the gate it reopens.
        const auto gate = _session_lifecycle_gate;
        (void) prelaunch::coordinator().on_session_end(
          prelaunch_generation,
          session_lifecycle_sync().stop_ends_session.load(),
          daemon_shutdown_requested(),
          [](std::string &reason) {
            return prelaunch_other_sessions_now(reason);
          },
          {
            [gate]() {
              return gate->try_fence_restore();
            },
            [gate]() {
              gate->release_restore_fence();
            },
          }
        );
      }
    }
#endif

    if (needs_refresh) {
      reload_configuration_from_file(config::stream.file_apps);
    }
  }

  bool proc_t::reload_configuration_from_file(const std::string &file_name) {
    auto parsed = parse(file_name);
    if (!parsed) {
      return false;
    }
    reload_configuration(std::move(*parsed));
    return true;
  }

  namespace {
    // Orders the reload that publishes a new library artwork index against the console and
    // autofill threads that read it. libstdc++ 15 deprecates the std::atomic_load and
    // std::atomic_store overloads for shared_ptr, which locked internally to the same effect.
    std::mutex &library_artwork_index_mutex() {
      static std::mutex mutex;
      return mutex;
    }
  }  // namespace

  void proc_t::reload_configuration(proc_t &&parsed) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _env = std::move(parsed._env);
    _apps = std::move(parsed._apps);
    auto index = std::move(parsed._library_artwork_index);
    {
      std::lock_guard<std::mutex> index_lock(library_artwork_index_mutex());
      _library_artwork_index.swap(index);
    }
    // The replaced index is released here, outside the lock.
    index.reset();
    library_catalog::autofill::notify();
  }

#if defined(POLARIS_TESTS)
  void proc_t::set_active_launch_for_tests(
      const ctx_t &app,
      std::shared_ptr<rtsp_stream::launch_session_t> launch_session) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _app = app;
    _app_id = 1;
    _launch_session = std::move(launch_session);
    sync.metadata_capture_owner = sync.capture_owner.load();
  }

#ifdef __linux__
  host_virtual_shutdown_test_result_t proc_t::host_virtual_shutdown_for_tests(
      std::string_view session_instance_id,
      pid_t child_pid,
      bool force_capture_failure,
      bool retry,
      bool wrong_owner,
      bool fail_first_destroy) {
    host_virtual_shutdown_test_result_t observed;
    int pidfd_error = 0;
    auto tracked_child = open_process_pidfd(child_pid, pidfd_error);
    auto live_child = open_process_pidfd(child_pid, pidfd_error);
    if (!tracked_child || !live_child) {
      return observed;
    }

    const auto previous_video = config::video;
    const auto previous_apps_file = config::stream.file_apps;
    const auto previous_state = confighttp::get_session_state();
    const auto previous_failure_pid = forced_isolated_session_capture_failure_pid;
    const auto previous_observer = host_virtual_shutdown_observer;
    auto previous_display = std::move(linux_vdisplay);
    host_virtual_shutdown_observer_t observer;
    observer.child_pid = child_pid;
    observer.fail_destroy_remaining = fail_first_destroy ? 1 : 0;
    auto restore = util::fail_guard([&]() {
      host_virtual_shutdown_observer = previous_observer;
      forced_isolated_session_capture_failure_pid = previous_failure_pid;
      linux_vdisplay = std::move(previous_display);
      config::video = previous_video;
      config::stream.file_apps = previous_apps_file;
      for (const auto &[name, state] : {
          std::pair {"idle"sv, confighttp::session_state_e::idle},
          std::pair {"initializing"sv, confighttp::session_state_e::initializing},
          std::pair {"cage_starting"sv, confighttp::session_state_e::cage_starting},
          std::pair {"game_launching"sv, confighttp::session_state_e::game_launching},
          std::pair {"streaming"sv, confighttp::session_state_e::streaming},
          std::pair {"paused"sv, confighttp::session_state_e::paused},
          std::pair {"tearing_down"sv, confighttp::session_state_e::tearing_down}}) {
        if (name == previous_state) confighttp::set_session_state(state);
      }
      // The fixture guard, not a failed shutdown, owns final child cleanup.
      placebo = false;
      _app = {};
      _app_id = -1;
      _app_name.clear();
      _launch_session.reset();
      _session_instance_id.clear();
      _detached_child_pidfds.clear();
    });

    config::stream.file_apps.clear();
    _app = {};
    _app.id = "252";
    _app.name = "Owned HVD test app";
    _app.detached = {"owned-hvd-test-child"};
    _app.exit_timeout = 0s;
    _app_id = 252;
    _app_name = _app.name;
    _app_prep_begin = _app.prep_cmds.cbegin();
    _app_prep_it = _app_prep_begin;
    _launch_session = std::make_shared<rtsp_stream::launch_session_t>();
    _launch_session->unique_id = "hvd-owner";
    _launch_session->session_token = "hvd-stop-test-token";
    _launch_session->expected_stream_mode = stream_display_policy::k_host_virtual_display;
    session_lifecycle_sync().metadata_capture_owner = session_lifecycle_sync().capture_owner.load();
    _session_instance_id = session_instance_id;
    _session_used_cage_compositor = false;
    _session_used_gamescope_runtime = false;
    _exact_generation_cleanup_complete = true;
    _detached_child_authority_complete = true;
    _detached_child_pidfds.emplace_back(std::move(*tracked_child));
    placebo = true;
    linux_vdisplay = virtual_display::vdisplay_t {};
    linux_vdisplay->active = true;
    linux_vdisplay->backend = virtual_display::backend_e::KWIN_VIRTUAL_OUTPUT;
    linux_vdisplay->output_name = "Virtual-owned-test";
    host_virtual_shutdown_observer = &observer;
    forced_isolated_session_capture_failure_pid = force_capture_failure ? child_pid : -1;
    observed.prepared = true;

    const auto result = request_session_shutdown(
      wrong_owner ? "foreign-owner" : "hvd-owner", "hvd-stop-test-token", true, true);
    observed.stopped = result.stopped;
    observed.completion_idle = confighttp::get_session_state() == "idle";
    observed.authority_rejected = result.snapshot.outcome != session_stop_outcome_t::allowed;
    observed.output_retained = linux_vdisplay && linux_vdisplay->active;
    observed.generation_retained = _session_instance_id == session_instance_id;
    observed.launch_owner_retained = _launch_session && _launch_session->unique_id == "hvd-owner";
    observed.app_retained = _app_id == 252 && _app.name == "Owned HVD test app";
    observed.child_alive = !pidfd_has_exited(*live_child);
    observed.destroy_calls = observer.destroy_calls;
    observed.revert_calls = observer.revert_calls;
    observed.child_reaped_before_destroy = observer.child_reaped_before_destroy;
    if (retry) {
      forced_isolated_session_capture_failure_pid = -1;
      const auto retried = request_session_shutdown("hvd-owner", "hvd-stop-test-token", true, true);
      observed.retry_stopped = retried.stopped;
      observed.retry_output_removed = !linux_vdisplay;
      observed.retry_context_retired = _session_instance_id.empty() &&
        !_launch_session && _app_id <= 0 && _detached_child_pidfds.empty();
      observed.retry_destroy_calls = observer.destroy_calls;
      observed.child_reaped_before_destroy = observer.child_reaped_before_destroy;
    }
    return observed;
  }

  host_virtual_shutdown_test_result_t host_virtual_shutdown_for_tests(
      std::string_view session_instance_id, pid_t child_pid,
      bool force_capture_failure, bool retry, bool wrong_owner, bool fail_first_destroy) {
    proc_t process {boost::process::v1::environment {}, {}};
    return process.host_virtual_shutdown_for_tests(
      session_instance_id, child_pid, force_capture_failure, retry, wrong_owner, fail_first_destroy);
  }
#endif

  std::pair<const void *, const void *> proc_t::session_lifecycle_identity_for_tests() const {
    return {_session_lifecycle_gate.get(), _session_lifecycle_sync.get()};
  }

  const void *proc_t::capture_preparation_owner_for_tests() const {
    return session_lifecycle_sync().capture_owner.load().get();
  }

  void proc_t::with_session_lifecycle_lock_for_tests(const std::function<void()> &callback) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    callback();
  }

#ifdef __linux__
  void proc_t::set_session_inhibitor_for_tests(std::unique_ptr<session_manager::lock_inhibitor_t> inhibitor) {
    std::lock_guard<std::recursive_mutex> lock(session_lifecycle_sync().mutex);
    _session_inhibitor = std::move(inhibitor);
  }

  void proc_t::set_epic_setup_metadata_for_tests(
      std::function<epic_library::snapshot_t(const std::vector<std::filesystem::path> &)> reader,
      std::function<void()> observer) {
    _epic_setup_metadata_reader = std::move(reader);
    _epic_setup.set_metadata_observer_for_tests(std::move(observer));
  }
#endif

  bool proc_t::begin_session_stop_for_tests() {
    return _session_lifecycle_gate->begin_stop();
  }

  void proc_t::finish_session_stop_for_tests(bool committed) {
    _session_lifecycle_gate->finish_stop(committed);
  }

  void proc_t::set_running_app_for_tests(const ctx_t &app) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _app = app;
    _app_id = static_cast<int>(util::from_view(app.id));
    placebo = true;
  }

  void proc_t::set_retained_gamepad_for_tests(std::shared_ptr<input::retained_gamepad_t> retained) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _retained_gamepad = std::move(retained);
  }

  void proc_t::set_exited_app_child_for_tests(boost::process::v1::child child) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _process = std::move(child);
    _app.auto_detach = false;
    _app.wait_all = false;
    placebo = false;
  }

  void proc_t::set_app_launch_time_for_tests(std::chrono::steady_clock::time_point launched) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _app_launch_time = launched;
  }

  void proc_t::set_stop_before_media_observer_for_tests(std::function<void()> observer) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _stop_before_media_observer_for_tests = std::move(observer);
  }

  void proc_t::set_session_shutdown_observer_for_tests(std::function<void(bool)> observer) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _session_shutdown_observer_for_tests = std::move(observer);
  }

  void proc_t::clear_running_app_for_tests() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    _app = ctx_t {};
    _app_id = 0;
    placebo = false;
  }
#endif

  proc_t::proc_t(boost::process::v1::environment &&env, std::vector<ctx_t> &&apps):
      _env(std::move(env)), _apps(std::move(apps)) {
    auto artwork = std::make_shared<library_artwork_index_t>();
    for (const auto &app : _apps) {
      const auto launcher = artwork_launcher_record(app);
      auto identity = library_catalog::digest(nlohmann::json::array({app.name,app.source,app.steam_appid,app.heroic_app_name,
        app.heroic_store,app.heroic_runner,app.lutris_slug,app.catalog_record_id,app.artwork_rom_system,app.artwork_rom_edition,
        app.rom_path,app.cmd,app.detached}).dump());
      artwork->emplace(app.uuid, library_artwork_entry_t {app.name,presentation_image_path(app),app.steam_appid,uses_bundled_utility_artwork(app),
        launcher.empty() && !uses_bundled_utility_artwork(app) && is_one_game(app,true),launcher,std::move(identity),
        app.artwork_rom_system,app.artwork_rom_edition});
    }
    _library_artwork_index = std::move(artwork);
  }

  std::shared_ptr<const library_artwork_index_t> proc_t::library_artwork_index() const {
    std::lock_guard<std::mutex> index_lock(library_artwork_index_mutex());
    return _library_artwork_index;
  }

  std::vector<ctx_t> proc_t::get_apps() const {
    return get_apps(*library_catalog::host()->snapshot());
  }

  std::vector<ctx_t> proc_t::get_apps(const library_catalog::state &catalog) const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    // Apply visibility to the published copy, after the host has assigned IDs.
    // Updates do not reload apps.json or touch the running session.
    auto published = _apps;
    if (!catalog.hidden.empty() || !catalog.error.empty())
      std::erase_if(published, [&](const auto &app) { return !catalog.visible_uuid(app.uuid); });
    return published;
  }

  std::optional<ctx_t> proc_t::published_app_for_asset(std::string_view id, const library_catalog::state &catalog) const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    // Match the numeric ID actually published in /applist, never a title, array index
    // or Steam ID. Copy just this row before the request reads files or renders text.
    const bool input_only = config::input.enable_input_only_mode && _app_id > 0 && _app_id != input_only_app_id;
    if (input_only ? (id != std::to_string(_app_id) && id != input_only_app_id_str && id != terminate_app_id_str)
                   : id == terminate_app_id_str) return {};
    const auto app = std::find_if(_apps.begin(), _apps.end(), [&](const ctx_t &entry) { return entry.id == id; });
    if (app == _apps.end() || !catalog.visible_uuid(app->uuid)) return {};
    return *app;
  }

  std::string proc_t::get_last_run_app_name() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _app_name;
  }

  std::string proc_t::get_running_app_uuid() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _app.uuid;
  }

  std::optional<ctx_t> proc_t::running_app_context() const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    if (_app_id == 0 || _app.uuid.empty() || !_launch_session) return std::nullopt;
    return _app;
  }

  std::optional<stream_stats_context_t> proc_t::try_stream_stats_context() const {
    auto &sync = session_lifecycle_sync();
    std::unique_lock<std::recursive_mutex> lifecycle_lock(sync.mutex, std::try_to_lock);
    if (!lifecycle_lock.owns_lock()) {
      return std::nullopt;
    }
    return stream_stats_context_t {
      .mangohud_configured = !_app.uuid.empty() && env_flag_enabled(_app, _env, "MANGOHUD"),
      .virtual_display = virtual_display,
      .game = _app_name,
      .game_uuid = _app.uuid,
    };
  }

  std::string proc_t::get_session_token() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session ? _launch_session->session_token : std::string {};
  }

  std::string proc_t::get_session_owner_unique_id() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session ? _launch_session->unique_id : std::string {};
  }

  std::shared_ptr<input::retained_gamepad_t> proc_t::retained_gamepad_for_owner(const std::string &unique_id) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session && !unique_id.empty() &&
      boost::iequals(_launch_session->unique_id, unique_id) ? _retained_gamepad : nullptr;
  }

  std::string proc_t::get_session_owner_device_name() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session ? _launch_session->device_name : std::string {};
  }

  bool proc_t::is_session_owner(const std::string &unique_id) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    // Case-insensitive: cert UUID formatting can differ across client stacks.
    return !_launch_session ||
           _launch_session->unique_id.empty() ||
           boost::iequals(_launch_session->unique_id, unique_id);
  }

  bool proc_t::session_uses_virtual_display() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return virtual_display;
  }

  bool proc_t::session_requires_immediate_teardown_on_disconnect() const {
#ifdef __linux__
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session &&
           _launch_session->expected_stream_mode ==
             stream_display_policy::k_desktop_takeover;
#else
    return false;
#endif
  }

  bool proc_t::session_allows_client_commands() {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return allow_client_commands;
  }

  void proc_t::mark_client_session_report_recorded(const std::string &unique_id) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    if (!_launch_session) {
      return;
    }

    if (unique_id.empty() || _launch_session->unique_id.empty() || _launch_session->unique_id == unique_id) {
      _client_session_report_recorded = true;
      _client_session_report_recorded_at = std::chrono::steady_clock::now();
      _client_session_report_recorded_unique_id = unique_id;
    }
  }

  bool proc_t::client_session_report_recorded() const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _client_session_report_recorded;
  }

  bool proc_t::session_display_mode_is_explicit() const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _launch_session && _launch_session->user_locked_virtual_display;
  }

  bool proc_t::current_app_has_mangohud() const {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    if (_app.uuid.empty()) {
      return false;
    }

    return env_flag_enabled(_app, _env, "MANGOHUD");
  }

  void proc_t::set_app_mangohud_configured(const std::string &uuid, const std::optional<std::string> &value) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    for (auto &app : _apps) {
      if (app.uuid == uuid) {
        if (value) app.env_vars["MANGOHUD"] = *value;
        else app.env_vars.erase("MANGOHUD");
        break;
      }
    }
  }

  void proc_t::set_app_steam_launch_mode_configured(const std::string &uuid, const std::string &mode) {
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    const auto normalized = normalize_steam_launch_mode(mode);
    auto apply = [&normalized](ctx_t &app) {
      app.steam_launch_mode = normalized;
      normalize_steam_library_app(app);
    };

    for (auto &app : _apps) {
      if (app.uuid == uuid) {
        apply(app);
      }
    }

    if (_app.uuid == uuid) {
      _app.steam_launch_mode = normalized;
    }
  }

  proc_t::session_lifecycle_sync_t &proc_t::session_lifecycle_sync() const {
    return *_session_lifecycle_sync;
  }

  session_stop_snapshot_t proc_t::get_session_stop_snapshot_locked(
    const std::string &unique_id,
    bool can_launch,
    std::string_view expected_token,
    bool require_exact_token,
    const rtsp_stream::session_snapshot_t &rtsp_snapshot,
    bool stop_in_progress,
    bool refresh_running
  ) {
    session_stop_snapshot_t snapshot;
    snapshot.running_app_id = refresh_running ? running() : _app_id;
    snapshot.had_running_app = snapshot.running_app_id > 0;
    snapshot.active_sessions = rtsp_snapshot.active_sessions + rtsp_snapshot.pending_sessions;
    snapshot.requester_role = rtsp_snapshot.requester_role;
    snapshot.stop_in_progress = stop_in_progress;
    snapshot.session_token = _launch_session ? _launch_session->session_token : std::string {};
    snapshot.token_available =
      !snapshot.session_token.empty() ||
      std::any_of(
        rtsp_snapshot.requester_session_tokens.begin(),
        rtsp_snapshot.requester_session_tokens.end(),
        [](const std::string &token) {
          return !token.empty();
        }
      );
    snapshot.owned_by_client =
      _launch_session &&
      !unique_id.empty() &&
      !_launch_session->unique_id.empty() &&
      boost::iequals(_launch_session->unique_id, unique_id);
    snapshot.game = _app_name;
    // Owner cert identity is enough; do not require sessiontoken for stop/cancel.
    // (Clients often send a stale token after disconnect and get a false 470.)
    const bool token_matches =
      snapshot.owned_by_client ||
      session_stop_token_matches(
        require_exact_token,
        expected_token,
        snapshot.session_token,
        rtsp_snapshot.requester_session_tokens
      );
    snapshot.outcome = evaluate_session_stop_request(
      can_launch,
      snapshot.had_running_app,
      snapshot.active_sessions,
      snapshot.owned_by_client,
      snapshot.requester_role,
      snapshot.stop_in_progress,
      token_matches
    );
    return snapshot;
  }

  session_status_view_t proc_t::get_session_status_view(const std::string &unique_id, bool can_launch) {
    auto guard = session_snapshot_guard_t::try_acquire(*_session_lifecycle_gate);
    const bool stop_observed = !guard.owns_snapshot();
    const auto rtsp_snapshot = rtsp_stream::session_snapshot(unique_id);
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);

    session_status_snapshot_t snapshot;
    snapshot.stop = get_session_stop_snapshot_locked(
      unique_id,
      can_launch,
      {},
      false,
      rtsp_snapshot,
      stop_observed
    );
    snapshot.viewer_count = rtsp_snapshot.viewer_count;
    snapshot.owner_unique_id = _launch_session ? _launch_session->unique_id : std::string {};
    snapshot.owner_device_name = _launch_session ? _launch_session->device_name : std::string {};
    snapshot.game = _app_name;
    snapshot.game_uuid = _app.uuid;
    snapshot.client_commands_enabled = allow_client_commands;
    snapshot.mangohud_configured = !_app.uuid.empty() && env_flag_enabled(_app, _env, "MANGOHUD");
    snapshot.virtual_display = virtual_display;
    snapshot.display_mode_explicit = _launch_session && _launch_session->user_locked_virtual_display;
    snapshot.mirror_desktop = _launch_session && _launch_session->mirror_desktop;
    snapshot.force_private_after_desktop_steam_shutdown =
      _launch_session && _launch_session->force_private_after_desktop_steam_shutdown;
    snapshot.requested_encoder_backend = _launch_session ?
      (_launch_session->encoder_backend_explicit ?
        _launch_session->encoder_backend :
        (initial_encoder.empty() ? "auto" : initial_encoder)) :
      std::string {};
    snapshot.effective_encoder_backend = _launch_session ?
      _launch_session->effective_encoder_backend : std::string {};
    snapshot.encoder_backend_explicit =
      _launch_session && _launch_session->encoder_backend_explicit;
    return {std::move(guard), std::move(snapshot)};
  }

  session_stop_snapshot_t proc_t::get_session_stop_snapshot(const std::string &unique_id, bool can_launch) {
    auto view = get_session_status_view(unique_id, can_launch);
    return std::move(view.snapshot.stop);
  }

  struct proc_t::session_shutdown_ticket_t::state_t {
    proc_t *process = nullptr; // server joins/drains before the proc owner can go away
    std::shared_ptr<session_lifecycle_gate_t> gate;
    std::shared_ptr<session_lifecycle_sync_t> sync;
    std::shared_ptr<void> pending_cancel;
    session_stop_result_t result;
    std::uint64_t generation = 0;
    bool owns_gate = false;
    bool consumed = false;
  };

  proc_t::session_shutdown_ticket_t::session_shutdown_ticket_t(std::unique_ptr<state_t> state):
      _state(std::move(state)) {}

  proc_t::session_shutdown_ticket_t::~session_shutdown_ticket_t() {
    if (_state->owns_gate) {
      _state->pending_cancel.reset();
      _state->gate->finish_stop(false, &_state->sync->native_end_ticket, _state.get());
    }
    const void *expected = _state.get();
    // A late old holder cannot clear a replacement ticket's projection.
    _state->sync->native_end_ticket.compare_exchange_strong(expected, nullptr);
  }

  bool proc_t::session_shutdown_ticket_t::publish_native_end() noexcept {
    if (!_state->owns_gate || _state->consumed) return false;
    _state->sync->native_end_ticket.store(_state.get());
    return true;
  }

  session_stop_result_t proc_t::session_shutdown_ticket_t::complete() {
    return _state->process->complete_session_shutdown(*this);
  }

  bool proc_t::native_end_pending() const {
    return session_lifecycle_sync().native_end_ticket.load() != nullptr;
  }

  session_snapshot_guard_t proc_t::try_session_status_guard() {
    return session_snapshot_guard_t::try_acquire_now(*_session_lifecycle_gate);
  }

  session_stop_result_t proc_t::request_session_shutdown(
      const std::string &unique_id, std::string_view expected_token,
      bool can_launch, bool require_exact_token) {
    auto admission = prepare_session_shutdown(unique_id, expected_token, can_launch, require_exact_token);
    return admission.ticket ? admission.ticket->complete() : std::move(admission.result);
  }

  proc_t::session_shutdown_admission_t proc_t::prepare_session_shutdown(
    const std::string &unique_id,
    std::string_view expected_token,
    bool can_launch,
    bool require_exact_token
  ) {
    session_shutdown_admission_t admission;
    auto &result = admission.result;
    if (!can_launch) {
      result.snapshot.outcome = session_stop_outcome_t::permission_denied;
      return admission;
    }
    // Check authority without a snapshot gate: an interactive launch holds
    // admission, but has released the process mutex. A rejected request must
    // not announce stop or invalidate that launch's lifecycle generation.
    std::shared_ptr<const char> expected_capture_owner;
    const bool admission_stop_in_progress = _session_lifecycle_gate->stop_in_progress();
    const auto admission_snapshot = rtsp_stream::session_snapshot(unique_id);
    {
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      expected_capture_owner = sync.metadata_capture_owner;
      result.snapshot = get_session_stop_snapshot_locked(
        unique_id, can_launch, expected_token, require_exact_token,
        admission_snapshot, admission_stop_in_progress, false);
      if (result.snapshot.outcome != session_stop_outcome_t::allowed) {
        return admission;
      }
      if (expected_capture_owner != sync.capture_owner.load()) {
        result.snapshot.outcome = session_stop_outcome_t::session_changed;
        return admission;
      }
    }
    // Allocate the holder before claiming admission. Any later refusal/exception drops only
    // this ticket's gate and pending capture cancellation; it never runs cleanup implicitly.
    auto state = std::make_unique<session_shutdown_ticket_t::state_t>();
    state->process = this; state->gate = _session_lifecycle_gate; state->sync = _session_lifecycle_sync;
    auto ticket = std::unique_ptr<session_shutdown_ticket_t>(new session_shutdown_ticket_t(std::move(state)));
    auto &owned = *ticket->_state;
    if (!_session_lifecycle_gate->begin_stop([&]() {
          owned.pending_cancel = cancel_capture_preparation_for_shutdown(
            unique_id, expected_token, can_launch, require_exact_token);
        }, [&]() {
          return session_lifecycle_sync().capture_owner.load() == expected_capture_owner;
        })) {
      result.snapshot.stop_in_progress = _session_lifecycle_gate->stop_in_progress();
      result.snapshot.outcome = result.snapshot.stop_in_progress ?
        session_stop_outcome_t::stop_in_progress : session_stop_outcome_t::session_changed;
      return admission;
    }
    owned.owns_gate = true;

    const auto rtsp_snapshot = rtsp_stream::session_snapshot(unique_id);
    {
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      result.snapshot = get_session_stop_snapshot_locked(
        unique_id,
        can_launch,
        expected_token,
        require_exact_token,
        rtsp_snapshot,
        false,
        false // metadata only: running() may itself enter blocking teardown
      );
      if (result.snapshot.outcome != session_stop_outcome_t::allowed) {
        return admission;
      }
      owned.generation = _session_generation;
    }

    owned.result = result;
    admission.ticket = std::move(ticket);
    return admission;
  }

  session_stop_result_t proc_t::complete_session_shutdown(session_shutdown_ticket_t &ticket) {
    auto &owned = *ticket._state;
    if (!owned.owns_gate || owned.consumed) throw std::logic_error("Session stop ticket already consumed");
    owned.consumed = true;
    auto result = owned.result;
    if (result.snapshot.had_running_app || result.snapshot.active_sessions > 0) {
      confighttp::set_session_state(confighttp::session_state_e::tearing_down);
      confighttp::emit_session_event("stream_stopping", "Stopping session");
    }
    rtsp_stream::terminate_sessions();

    {
      auto &sync = session_lifecycle_sync();
      std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
      if (_session_generation != owned.generation) {
        result.snapshot.outcome = session_stop_outcome_t::session_changed;
        return result;
      }
      if (result.snapshot.had_running_app) {
        // running() can itself retire an exited app; that is still this purposeful End.
        const session_end_request_scope_t ending {sync.stop_ends_session};
#ifdef POLARIS_TESTS
        if (_session_shutdown_observer_for_tests) _session_shutdown_observer_for_tests(false);
#endif
        if (running() > 0) terminate_impl(false, true);
#ifdef POLARIS_TESTS
        if (_session_shutdown_observer_for_tests) _session_shutdown_observer_for_tests(true);
#endif
      }
#ifdef __linux__
      if (!_host_virtual_cleanup_pending) {
#endif
#if defined(POLARIS_TESTS) && defined(__linux__)
        if (host_virtual_shutdown_observer) {
          ++host_virtual_shutdown_observer->revert_calls;
        } else
#endif
        display_device::revert_configuration();
        result.stopped = result.snapshot.had_running_app || result.snapshot.active_sessions > 0;
#ifdef __linux__
      }
#endif
    }

#ifdef __linux__
    // The restore worker may read process metadata. Wait with neither metadata nor gate
    // mutex held; keep this ticket's stop admission/projection until its fence unwinds.
    if (session_lifecycle_sync().native_end_ticket.load() == ticket._state.get() &&
        _session_lifecycle_gate->restore_fenced()) prelaunch::coordinator().wait_for_restore();
#endif
    owned.pending_cancel.reset();
    _session_lifecycle_gate->finish_stop(true, &owned.sync->native_end_ticket, ticket._state.get());
    owned.owns_gate = false;
    return result;
  }

  bool proc_t::session_shutdown_requested() const {
    return _session_lifecycle_gate->stop_in_progress();
  }

  boost::process::environment proc_t::get_env() {
    // _env is rewritten across a session's life -- every POLARIS_* var at
    // launch, then STATUS on resume, pause, and terminate -- always under this
    // lock. Callers run on other threads: the server-command and undo-command
    // runners in stream.cpp copy it while terminate_impl is writing STATUS.
    // boost's environment owns a native block, so an unlocked copy can read
    // pointers that operator[] just reallocated.
    auto &sync = session_lifecycle_sync();
    std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex);
    return _env;
  }

  proc_t::~proc_t() {
    // It's not safe to call terminate() here because our proc_t is a static variable
    // that may be destroyed after the Boost loggers have been destroyed. Instead,
    // we return a deinit_t to main() to handle termination when we're exiting.
    // Once we reach this point here, termination must have already happened.
    assert(!placebo);
    assert(!_process.running());
  }

  std::string_view::iterator find_match(std::string_view::iterator begin, std::string_view::iterator end) {
    int stack = 0;

    // The bound is tested before the dereference. The previous do/while
    // incremented first and read *begin before checking it against end, so an
    // unmatched bracket read one past the view on its way to the throw.
    for (; begin != end; ++begin) {
      switch (*begin) {
        case '(':
          ++stack;
          break;
        case ')':
          --stack;
      }
      if (stack == 0) {
        return begin;
      }
    }

    throw std::out_of_range("Missing closing bracket \')\'");
  }

  template<class Environment>
  std::string parse_env_val(Environment &env, const std::string_view &val_raw) {
    auto pos = std::begin(val_raw);
    auto dollar = std::find(pos, std::end(val_raw), '$');

    std::stringstream ss;

    while (dollar != std::end(val_raw)) {
      auto next = dollar + 1;
      if (next != std::end(val_raw)) {
        switch (*next) {
          case '(':
            {
              ss.write(pos, (dollar - pos));
              auto var_begin = next + 1;
              auto var_end = find_match(next, std::end(val_raw));
              auto var_name = std::string {var_begin, var_end};

#ifdef _WIN32
              // Windows treats environment variable names in a case-insensitive manner,
              // so we look for a case-insensitive match here. This is critical for
              // correctly appending to PATH on Windows.
              auto itr = std::find_if(env.cbegin(), env.cend(), [&](const auto &e) {
                return boost::iequals(e.get_name(), var_name);
              });
              if (itr != env.cend()) {
                // Use an existing case-insensitive match
                var_name = itr->get_name();
              }
#endif

              ss << env[var_name].to_string();

              pos = var_end + 1;
              next = var_end;

              break;
            }
          case '$':
            ss.write(pos, (next - pos));
            pos = next + 1;
            ++next;
            break;
        }

        dollar = std::find(next, std::end(val_raw), '$');
      } else {
        dollar = next;
      }
    }

    ss.write(pos, (dollar - pos));

    return ss.str();
  }

  /**
   * @brief Migrate the applications stored in the file tree by merging in a new app.
   *
   * This function updates the application entries in *fileTree_p* using the data in *inputTree_p*.
   * If an app in the file tree does not have a UUID, one is generated and inserted.
   * If an app with the same UUID as the new app is found, it is replaced.
   * Additionally, empty keys (such as "prep-cmd" or "detached") and keys no longer needed ("launching", "index")
   * are removed from the input.
   *
   * Legacy versions of Sunshine/Apollo stored boolean and integer values as strings.
   * The following keys are converted:
   *   - Boolean keys: "exclude-global-prep-cmd", "elevated", "auto-detach", "wait-all",
   *                     "use-app-identity", "per-client-app-identity", "desktop-mirror", "virtual-display",
   *                     "close-desktop-steam-for-private"
   *   - Integer keys: "exit-timeout"
   *
   * A migration version is stored in the file tree (under "version") so that future changes can be applied.
   *
   * @param fileTree_p Pointer to the JSON object representing the file tree.
   * @param inputTree_p Pointer to the JSON object representing the new app.
   */
  void migrate_apps(nlohmann::json* fileTree_p, nlohmann::json* inputTree_p) {
    std::string new_app_uuid;

    if (inputTree_p) {
      // If the input contains a non-empty "uuid", use it; otherwise generate one.
      new_app_uuid = json_string_member_or(*inputTree_p, "uuid");
      if (!new_app_uuid.empty()) {
        (*inputTree_p)["uuid"] = new_app_uuid;
      } else {
        new_app_uuid = uuid_util::uuid_t::generate().string();
        (*inputTree_p)["uuid"] = new_app_uuid;
      }

      // Remove "prep-cmd" if empty.
      if (inputTree_p->contains("prep-cmd") && (*inputTree_p)["prep-cmd"].empty()) {
        inputTree_p->erase("prep-cmd");
      }

      // Remove "detached" if empty.
      if (inputTree_p->contains("detached") && (*inputTree_p)["detached"].empty()) {
        inputTree_p->erase("detached");
      }

      // Remove keys that are no longer needed.
      inputTree_p->erase("launching");
      inputTree_p->erase("index");
    }

    // Get the current apps array; if it doesn't exist, create one.
    nlohmann::json newApps = nlohmann::json::array();
    if (fileTree_p->contains("apps") && (*fileTree_p)["apps"].is_array()) {
      for (auto &app : (*fileTree_p)["apps"]) {
        // For apps without a UUID, generate one and remove "launching".
        const auto existing_uuid = json_string_member_or(app, "uuid");
        if (existing_uuid.empty()) {
          const auto generated_uuid = uuid_util::uuid_t::generate().string();
          BOOST_LOG(warning) << "App [" << json_app_label(app) << "] has missing or invalid [uuid] in apps.json; generating a new UUID.";
          app["uuid"] = generated_uuid;
          app.erase("launching");
          newApps.push_back(std::move(app));
        } else {
          // If an app with the same UUID as the new app is found, replace it.
          if (!new_app_uuid.empty() && existing_uuid == new_app_uuid) {
            newApps.push_back(*inputTree_p);
            new_app_uuid.clear();
          } else {
            newApps.push_back(std::move(app));
          }
        }
      }
    }
    // If the new app's UUID has not been merged yet, add it.
    if (!new_app_uuid.empty() && inputTree_p) {
      newApps.push_back(*inputTree_p);
    }
    (*fileTree_p)["apps"] = newApps;
  }

  void migration_v2(nlohmann::json& fileTree) {
    static const int this_version = 2;
    // Determine the current migration version (default to 1 if not present).
    int file_version = json_int_member_or(fileTree, "version", 1);
    if (fileTree.contains("version") && !coerce_json_int(fileTree["version"]).has_value()) {
      BOOST_LOG(info) << "Cannot parse apps.json version, treating as v1.";
    }

    // If the version is less than this_version, perform legacy conversion.
    if (file_version < this_version) {
      BOOST_LOG(info) << "Migrating app list from v1 to v2...";
      migrate_apps(&fileTree, nullptr);

      // Keys to convert to booleans along with the parser defaults for invalid legacy values.
      const std::vector<std::pair<std::string, bool>> boolean_keys = {
        {"allow-client-commands", true},
        {"exclude-global-prep-cmd", false},
        {"exclude-global-state-cmd", false},
        {"elevated", false},
        {"auto-detach", true},
        {"wait-all", true},
        {"use-app-identity", false},
        {"per-client-app-identity", false},
        {"desktop-mirror", false},
        {"close-desktop-steam-for-private", false},
        {"virtual-display", false},
        {"virtual-display-primary", false},
        {"terminate-on-pause", false}
      };

      // Keys to convert to integers along with the parser defaults for invalid legacy values.
      const std::vector<std::pair<std::string, int>> integer_keys = {
        {"exit-timeout", 5},
        {"scale-factor", 100},
        {"last-launched", 0}
      };

      // Walk through each app and convert legacy string values.
      if (!fileTree.contains("apps") || !fileTree["apps"].is_array()) {
        fileTree["apps"] = nlohmann::json::array();
      }

      for (auto &app : fileTree["apps"]) {
        for (const auto &[key, default_value] : boolean_keys) {
          if (app.contains(key)) {
            app[key] = coerce_json_bool(app[key], default_value);
          }
        }

        for (const auto &[key, default_value] : integer_keys) {
          if (app.contains(key)) {
            if (const auto parsed_value = coerce_json_int(app[key]); parsed_value.has_value()) {
              app[key] = *parsed_value;
            } else {
              BOOST_LOG(warning) << "App [" << json_app_label(app) << "] has invalid [" << key << "] in legacy apps.json; using default [" << default_value << "].";
              app[key] = default_value;
            }
          }
        }

        // For each entry in the "prep-cmd" array, convert "elevated" if necessary.
        if (app.contains("prep-cmd") && app["prep-cmd"].is_array()) {
          for (auto &prep : app["prep-cmd"]) {
            if (prep.contains("elevated")) {
              prep["elevated"] = coerce_json_bool(prep["elevated"], false);
            }
          }
        }
      }

      // Update migration version to this_version.
      fileTree["version"] = this_version;

      BOOST_LOG(info) << "Migrated app list from v1 to v2.";
    }
  }

  void migration_v3(nlohmann::json &fileTree) {
    static const int this_version = 7;
    int file_version = json_int_member_or(fileTree, "version", 0);
    if (fileTree.contains("version") && !coerce_json_int(fileTree["version"]).has_value()) {
      BOOST_LOG(info) << "Cannot parse apps.json version while checking Steam launch migration, treating as v0.";
    }

    if (file_version >= this_version) {
      return;
    }

    if (!fileTree.contains("apps") || !fileTree["apps"].is_array()) {
      fileTree["version"] = this_version;
      return;
    }

    for (auto &app : fileTree["apps"]) {
      const auto app_name = json_string_member_or(app, "name");
      if (is_steam_big_picture_name(app_name)) {
        continue;
      }

      auto steam_appid = json_string_member_or(app, "steam-appid");
      const auto source = json_string_member_or(app, "source", steam_appid.empty() ? "manual" : "steam");

      if (steam_appid.empty()) {
        if (const auto detected = extract_steam_appid_from_command(json_string_member_or(app, "cmd")); detected) {
          steam_appid = *detected;
        } else if (app.contains("detached") && app["detached"].is_array()) {
          for (const auto &detached_val : app["detached"]) {
            if (!detached_val.is_string()) {
              continue;
            }
            if (const auto detected = extract_steam_appid_from_command(detached_val.get<std::string>()); detected) {
              steam_appid = *detected;
              break;
            }
          }
        }
      }

      if (steam_appid.empty() && !boost::iequals(source, "steam")) {
        continue;
      }

      if (steam_appid.empty()) {
        continue;
      }

      app["source"] = "steam";
      app["steam-appid"] = steam_appid;

      std::string reference_cmd = json_string_member_or(app, "cmd");
      std::vector<nlohmann::json> preserved_detached;

      if (app.contains("detached") && app["detached"].is_array()) {
        for (const auto &detached_val : app["detached"]) {
          if (!detached_val.is_string()) {
            preserved_detached.emplace_back(detached_val);
            continue;
          }

          auto cmd = detached_val.get<std::string>();
          if (command_is_steam_library_launch_component(cmd)) {
            if (reference_cmd.empty()) {
              reference_cmd = cmd;
            }
            continue;
          }

          preserved_detached.emplace_back(std::move(cmd));
        }
      }

      if (app.contains("cmd")) {
        auto cmd = json_string_member_or(app, "cmd");
        if (!cmd.empty() && command_is_steam_library_launch_component(cmd)) {
          if (reference_cmd.empty()) {
            reference_cmd = cmd;
          }
          BOOST_LOG(info) << "Migrating Steam library primary command into detached launch components for ["
                          << json_app_label(app) << ']';
          app["cmd"] = "";
        }
      }

      const auto steam_launch_mode = proc::normalize_steam_launch_mode(json_string_member_or(app, "steam-launch-mode", "direct"));
      app["steam-launch-mode"] = steam_launch_mode;
      const auto canonical_commands = canonical_steam_library_launch_commands(reference_cmd, steam_appid, steam_launch_mode);
      nlohmann::json detached_commands = nlohmann::json::array();
      for (const auto &cmd : canonical_commands) {
        BOOST_LOG(info) << "Migrating Steam library launch command for [" << json_app_label(app)
                        << "] to [" << cmd << ']';
        detached_commands.push_back(cmd);
      }
      for (const auto &cmd : preserved_detached) {
        detached_commands.push_back(cmd);
      }
      app["detached"] = std::move(detached_commands);

      bool has_shutdown = false;
      if (app.contains("prep-cmd") && app["prep-cmd"].is_array()) {
        for (auto &prep : app["prep-cmd"]) {
          if (!prep.is_object()) {
            continue;
          }

          auto undo_cmd = json_string_member_or(prep, "undo");
          if (command_contains_steam_big_picture_close(undo_cmd)) {
            const auto shutdown_cmd = canonical_steam_shutdown_command(undo_cmd);
            BOOST_LOG(info) << "Migrating Steam cleanup command for [" << json_app_label(app)
                            << "] from [" << undo_cmd << "] to [" << shutdown_cmd << ']';
            prep["undo"] = shutdown_cmd;
            undo_cmd = shutdown_cmd;
          }

          if (command_requests_steam_shutdown(json_string_member_or(prep, "do")) ||
              command_requests_steam_shutdown(undo_cmd)) {
            has_shutdown = true;
          }
        }
      }

      if (!has_shutdown) {
        std::string reference_cmd = "steam";
        if (app.contains("detached") && app["detached"].is_array() && !app["detached"].empty() && app["detached"][0].is_string()) {
          reference_cmd = app["detached"][0].get<std::string>();
        }
        const auto shutdown_cmd = canonical_steam_shutdown_command(reference_cmd);
        if (!app.contains("prep-cmd") || !app["prep-cmd"].is_array()) {
          app["prep-cmd"] = nlohmann::json::array();
        }
        app["prep-cmd"].push_back({
          {"undo", shutdown_cmd}
        });
        BOOST_LOG(info) << "Migrating Steam library cleanup undo command for [" << json_app_label(app)
                        << "] [" << shutdown_cmd << ']';
      }
    }

    fileTree["version"] = this_version;
    BOOST_LOG(info) << "Migrated Steam library launch handling to v7.";
  }

  void migration_v4(nlohmann::json &fileTree) {
    // Older hosts added a launcher tile when a saved Lutris game existed.
    // A discovery opt-in must never add an unrelated app during upgrade.
    if (json_int_member_or(fileTree, "version", 0) < 8) fileTree["version"] = 8;
  }

  void migration_v5(nlohmann::json &fileTree) {
    // SB-5: persist mode-neutral Steam library apps. Nested gamescope WSI is
    // path policy (stream_runtime wrap), not per-app polaris-gamescope-session shell.
    // Optional "Steam Big Picture" entry may keep the session helper.
    static const int this_version = 9;
    int file_version = json_int_member_or(fileTree, "version", 0);
    if (fileTree.contains("version") && !coerce_json_int(fileTree["version"]).has_value()) {
      BOOST_LOG(info) << "Cannot parse apps.json version while unwrapping polaris-gamescope-session apps, treating as v0.";
    }

    if (file_version >= this_version) {
      return;
    }

    if (!fileTree.contains("apps") || !fileTree["apps"].is_array()) {
      fileTree["version"] = this_version;
      return;
    }

    int unwrapped = 0;
    for (auto &app : fileTree["apps"]) {
      if (!app.is_object()) {
        continue;
      }

      const auto app_name = json_string_member_or(app, "name");
      if (is_steam_big_picture_name(app_name)) {
        continue;
      }

      const auto source = json_string_member_or(app, "source");
      const auto cmd = json_string_member_or(app, "cmd");
      bool session_wired = boost::iequals(source, "polaris-gamescope-session") ||
                           command_uses_polaris_gamescope_session(cmd);

      std::string appid = json_string_member_or(app, "steam-appid");
      if (app.contains("prep-cmd") && app["prep-cmd"].is_array()) {
        for (const auto &prep : app["prep-cmd"]) {
          if (!prep.is_object()) {
            continue;
          }
          const auto do_cmd = json_string_member_or(prep, "do");
          const auto undo_cmd = json_string_member_or(prep, "undo");
          if (command_uses_polaris_gamescope_session(do_cmd) || command_uses_polaris_gamescope_session(undo_cmd)) {
            session_wired = true;
          }
          if (appid.empty()) {
            if (const auto detected = extract_steam_appid_from_command(do_cmd); detected) {
              appid = *detected;
            }
          }
        }
      }
      if (appid.empty() && app.contains("detached") && app["detached"].is_array()) {
        for (const auto &detached_val : app["detached"]) {
          if (!detached_val.is_string()) {
            continue;
          }
          const auto detached_cmd = detached_val.get<std::string>();
          if (command_uses_polaris_gamescope_session(detached_cmd)) {
            session_wired = true;
          }
          if (appid.empty()) {
            if (const auto detected = extract_steam_appid_from_command(detached_cmd); detected) {
              appid = *detected;
            }
          }
        }
      }
      if (appid.empty()) {
        if (const auto detected = extract_steam_appid_from_command(cmd); detected) {
          appid = *detected;
        }
      }

      if (!session_wired || appid.empty()) {
        continue;
      }

      app["source"] = "steam";
      app["steam-appid"] = appid;
      app["steam-launch-mode"] = std::string {proc::STEAM_LAUNCH_MODE_DIRECT};
      app["cmd"] = "";
      app["auto-detach"] = true;
      app["wait-all"] = true;
      if (!app.contains("exit-timeout")) {
        app["exit-timeout"] = 5;
      }

      const auto canonical = canonical_steam_library_launch_commands(
        "steam",
        appid,
        std::string {proc::STEAM_LAUNCH_MODE_DIRECT}
      );
      nlohmann::json detached = nlohmann::json::array();
      for (const auto &launch_cmd : canonical) {
        detached.push_back(launch_cmd);
      }
      app["detached"] = std::move(detached);

      nlohmann::json prep = nlohmann::json::array();
      if (app.contains("prep-cmd") && app["prep-cmd"].is_array()) {
        for (const auto &entry : app["prep-cmd"]) {
          if (!entry.is_object()) {
            continue;
          }
          const auto do_cmd = json_string_member_or(entry, "do");
          const auto undo_cmd = json_string_member_or(entry, "undo");
          if (command_uses_polaris_gamescope_session(do_cmd) || command_uses_polaris_gamescope_session(undo_cmd)) {
            continue;
          }
          prep.push_back(entry);
        }
      }
      bool has_shutdown = false;
      for (const auto &entry : prep) {
        if (entry.is_object() && command_requests_steam_shutdown(json_string_member_or(entry, "undo"))) {
          has_shutdown = true;
          break;
        }
      }
      if (!has_shutdown) {
        prep.push_back({{"undo", canonical_steam_shutdown_undo()}});
      }
      app["prep-cmd"] = std::move(prep);

      BOOST_LOG(info) << "Migrated polaris-gamescope-session hardwire for [" << json_app_label(app)
                      << "] to mode-neutral steam-appid=" << appid;
      ++unwrapped;
    }

    fileTree["version"] = this_version;
    if (unwrapped > 0) {
      BOOST_LOG(info) << "Migrated " << unwrapped << " Steam library apps to mode-neutral launch (SB-5 v9).";
    }
  }

  std::size_t migrate_legacy_bundled_desktop(nlohmann::json &fileTree) {
    if (!fileTree.contains("apps") || !fileTree["apps"].is_array()) {
      return 0;
    }

    std::size_t migrated = 0;
    for (auto &app : fileTree["apps"]) {
      if (!app.is_object() || app.contains("desktop-mirror")) {
        continue;
      }

      const auto absent_or_empty_string = [&app](const char *key) {
        return !app.contains(key) || (app[key].is_string() && app[key].get<std::string>().empty());
      };
      const auto absent_or_empty_array = [&app](const char *key) {
        return !app.contains(key) || (app[key].is_array() && app[key].empty());
      };
      const auto absent_or_false = [&app](const char *key) {
        return !app.contains(key) || (app[key].is_boolean() && !app[key].get<bool>());
      };
      const bool manual_source = !app.contains("source") ||
                                 (app["source"].is_string() && boost::iequals(app["source"].get<std::string>(), "manual"));

      const bool legacy_desktop_identity =
        app.contains("name") && app["name"].is_string() && app["name"].get<std::string>() == "Desktop" &&
        app.contains("image-path") && app["image-path"].is_string() && app["image-path"].get<std::string>() == "desktop.png" &&
        manual_source &&
        absent_or_empty_string("cmd") &&
        absent_or_empty_string("steam-appid") &&
        absent_or_empty_array("detached") &&
        absent_or_empty_array("prep-cmd") &&
        absent_or_empty_array("state-cmd");
      const bool malformed_virtual_display = app.contains("virtual-display") && !app["virtual-display"].is_boolean();
      const bool malformed_client_commands = app.contains("allow-client-commands") && !app["allow-client-commands"].is_boolean();
      if (legacy_desktop_identity && (malformed_virtual_display || malformed_client_commands)) {
        // The parser's legacy recovery pass coerces string booleans. Record an
        // explicit non-mirror decision first so malformed modern fields cannot
        // become eligible after that retry.
        app["desktop-mirror"] = false;
        continue;
      }

      const bool exact_legacy_desktop =
        legacy_desktop_identity &&
        absent_or_false("virtual-display") &&
        absent_or_false("allow-client-commands");
      if (exact_legacy_desktop) {
        app["desktop-mirror"] = true;
        BOOST_LOG(info) << "Migrated the bundled legacy Desktop app to explicit desktop-mirror launch semantics.";
        ++migrated;
      }
    }

    return migrated;
  }

  void migration_v6(nlohmann::json &fileTree) {
    // The bundled Desktop app predates an explicit launch semantic. Preserve
    // that exact legacy entry as a desktop mirror without inferring behavior
    // from the display name alone: a user app is allowed to be named Desktop.
    static const int this_version = 10;
    const int file_version = json_int_member_or(fileTree, "version", 0);
    if (file_version >= this_version) {
      return;
    }

    migrate_legacy_bundled_desktop(fileTree);

    fileTree["version"] = this_version;
  }

  void migration_v7(nlohmann::json &fileTree) {
    // Polaris v1.3.13 and earlier imported Heroic titles as one exact detached
    // path-style URI. Rewrite only that proven Polaris shape; arbitrary user commands,
    // mixed detached lists, and non-Heroic apps are deliberately left untouched.
    static const int this_version = 11;
    const int file_version = json_int_member_or(fileTree, "version", 0);
    if (file_version >= this_version) {
      return;
    }

    std::size_t migrated = 0;
    if (fileTree.contains("apps") && fileTree["apps"].is_array()) {
      for (auto &app : fileTree["apps"]) {
        if (!app.is_object() || !boost::iequals(json_string_member_or(app, "source"), "heroic") ||
            !json_string_member_or(app, "cmd").empty() ||
            !app.contains("detached") || !app["detached"].is_array() || app["detached"].size() != 1 ||
            !app["detached"][0].is_string()) {
          continue;
        }

        const auto legacy = game_library::parse_legacy_heroic_launch_command(
          app["detached"][0].get<std::string>()
        );
        if (!legacy) {
          continue;
        }

        app["detached"][0] = legacy->command;
        app["source"] = "heroic";
        app["heroic-app-name"] = legacy->app_name;
        app["heroic-store"] = legacy->store;
        app["heroic-runner"] = legacy->runner;
        app["heroic-install"] = game_library::heroic_install_name(legacy->install);
        ++migrated;
      }
    }

    fileTree["version"] = this_version;
    if (migrated > 0) {
      BOOST_LOG(info) << "Migrated " << migrated << " Heroic library app(s) to the canonical launch contract (v11).";
    }
  }

  void migration_v8(nlohmann::json &fileTree) {
    // v10 introduced the Desktop semantic, but v11 catalogs already written by
    // Polaris skipped that migration. Re-run only the exact legacy bundled
    // identity so those catalogs cannot inherit a paired virtual-display mode.
    static const int this_version = 12;
    const int file_version = json_int_member_or(fileTree, "version", 0);
    if (file_version >= this_version) {
      return;
    }

    const auto migrated = migrate_legacy_bundled_desktop(fileTree);
    fileTree["version"] = this_version;
    if (migrated > 0) {
      BOOST_LOG(info) << "Migrated " << migrated << " bundled legacy Desktop app(s) to explicit desktop-mirror launch semantics (v12).";
    }
  }

  void migration_v9(nlohmann::json &fileTree) {
    // Polaris v1.4.0 initially hid Flatpak Heroic during protocol activation. Rewrite
    // only one exact generated detached command whose scanner metadata or legacy URI
    // proves its identity. Preserve UUIDs, artwork, profiles, prep commands, and every
    // unrelated app field. Native Heroic commands remain headless and unchanged.
    static const int this_version = 13;
    const int file_version = json_int_member_or(fileTree, "version", 0);
    if (file_version >= this_version) {
      return;
    }

    std::size_t migrated = 0;
    if (fileTree.contains("apps") && fileTree["apps"].is_array()) {
      for (auto &app : fileTree["apps"]) {
        if (!app.is_object() || !boost::iequals(json_string_member_or(app, "source"), "heroic") ||
            !json_string_member_or(app, "cmd").empty() ||
            !app.contains("detached") || !app["detached"].is_array() || app["detached"].size() != 1 ||
            !app["detached"][0].is_string()) {
          continue;
        }

        const auto existing_command = app["detached"][0].get<std::string>();
        auto heroic = game_library::heroic_game_from_metadata(
          json_string_member_or(app, "heroic-app-name"),
          json_string_member_or(app, "heroic-store"),
          json_string_member_or(app, "heroic-runner"),
          json_string_member_or(app, "heroic-install")
        );
        if (!heroic) {
          heroic = game_library::parse_legacy_heroic_launch_command(existing_command);
        }
        if (!heroic || heroic->install != game_library::launcher_install_t::flatpak) {
          continue;
        }

        const auto generated_forms = game_library::heroic_launch_commands_for_install(
          heroic->store,
          heroic->app_name,
          heroic->install
        );
        if (std::find(generated_forms.begin(), generated_forms.end(), existing_command) == generated_forms.end()) {
          continue;
        }

        bool changed = false;
        if (existing_command != heroic->command) {
          app["detached"][0] = heroic->command;
          changed = true;
        }

        const std::array<std::pair<const char *, std::string>, 4> metadata {{
          {"heroic-app-name", heroic->app_name},
          {"heroic-store", heroic->store},
          {"heroic-runner", heroic->runner},
          {"heroic-install", game_library::heroic_install_name(heroic->install)},
        }};
        for (const auto &[key, value] : metadata) {
          if (json_string_member_or(app, key) != value) {
            app[key] = value;
            changed = true;
          }
        }

        if (changed) {
          ++migrated;
        }
      }
    }

    fileTree["version"] = this_version;
    if (migrated > 0) {
      BOOST_LOG(info) << "Migrated " << migrated
                      << " Flatpak Heroic app(s) to visible cold-start activation (v13).";
    }
  }

  void migration_v10(nlohmann::json &fileTree) {
    // The Heroic launcher entry was published without an image, so clients showed the generic
    // box where the Lutris entry has its own poster. Give the launcher entry the bundled Heroic
    // poster only while it still has no image; imported games and chosen images stay as they are.
    static const int this_version = 14;
    const int file_version = json_int_member_or(fileTree, "version", 0);
    if (file_version >= this_version) {
      return;
    }

    int migrated = 0;
    if (fileTree.contains("apps") && fileTree["apps"].is_array()) {
      for (auto &app : fileTree["apps"]) {
        if (!is_heroic_launcher_app(app) || !boost::trim_copy(json_string_member_or(app, "image-path")).empty()) {
          continue;
        }
        app["image-path"] = "heroic.png";
        ++migrated;
      }
    }

    fileTree["version"] = this_version;
    if (migrated > 0) {
      BOOST_LOG(info) << "Gave " << migrated << " Heroic launcher app(s) the bundled Heroic image (v14).";
    }
  }

  void migration_v11(nlohmann::json &fileTree) {
    static const int this_version = 15;
    if (json_int_member_or(fileTree, "version", 0) >= this_version) {
      return;
    }
    int migrated = 0;
    if (fileTree.contains("apps") && fileTree["apps"].is_array()) {
      for (auto &app : fileTree["apps"]) {
        if (!app.is_object() || app.contains("launch-as")) {
          continue;
        }
        // Preserve legacy flags and their JSON types; the basis detects later
        // edits made by an older console without rewriting hand-edited values.
        app["launch-as"] = launch_as_from_legacy(app);
        app["launch-as-basis"] = legacy_basis(app);
        ++migrated;
      }
    }
    fileTree["version"] = this_version;
    if (migrated > 0) {
      BOOST_LOG(info) << "Gave " << migrated << " app(s) a Launch as setting from their old display flags (v15).";
    }
  }

  void migrate(nlohmann::json& fileTree, const std::string& fileName) {
    int last_version = 15;

    int file_version = json_int_member_or(fileTree, "version", 0);
    if (fileTree.contains("version") && !coerce_json_int(fileTree["version"]).has_value()) {
      BOOST_LOG(info) << "Cannot parse apps.json version while checking migrations, treating as v0.";
    }

    if (file_version < last_version) {
      migration_v2(fileTree);
      migration_v3(fileTree);
      migration_v4(fileTree);
      migration_v5(fileTree);
      migration_v6(fileTree);
      migration_v7(fileTree);
      migration_v8(fileTree);
      migration_v9(fileTree);
      migration_v10(fileTree);
      migration_v11(fileTree);
      file_handler::write_file(fileName.c_str(), fileTree.dump(4));
    }
  }

  std::optional<proc::proc_t> parse(const std::string &file_name) {

    // Linux's native Boost environment writes to the host. Copy it while
    // serialized with platform writers; app expansion then uses owned strings.
    auto current_environment = [] {
#ifdef __linux__
      std::lock_guard lock(process_environment::mutex);
      return boost::process::v1::environment {boost::this_process::environment()};
#else
      return boost::this_process::environment();
#endif
    };
    auto this_env = current_environment();

    std::set<std::string> ids;
    std::vector<proc::ctx_t> apps;
    int i = 0;

    size_t fail_count = 0;
    do {
      // Read the JSON file into a tree.
      nlohmann::json tree;
      try {
        std::string content = file_handler::read_file(file_name.c_str());
        tree = nlohmann::json::parse(content);
      } catch (const std::exception& e) {
        BOOST_LOG(warning) << "Couldn't read apps.json properly! Apps will not be loaded."sv;
        break;
      }

      try {
        migrate(tree, file_name);

        if (tree.contains("env") && tree["env"].is_object()) {
#ifdef __linux__
          std::lock_guard lock(process_environment::mutex);
          auto native_environment = boost::this_process::environment();
#else
          auto &native_environment = this_env;
#endif
          // Preserve apps.json's host environment updates and ordered expansion.
          for (auto &item : tree["env"].items()) {
            native_environment[item.key()] = parse_env_val(native_environment, item.value().get<std::string>());
          }
#ifdef __linux__
          this_env = boost::process::v1::environment {native_environment};
#endif
        }

        // Ensure the "apps" array exists.
        if (!tree.contains("apps") || !tree["apps"].is_array()) {
          BOOST_LOG(warning) << "No apps were defined in apps.json!!!"sv;
          break;
        }

        // Iterate over each application in the "apps" array.
        for (auto &app_node : tree["apps"]) {
          proc::ctx_t ctx;
          ctx.idx = std::to_string(i);
          ctx.uuid = app_node.at("uuid");

          // Build the list of preparation commands.
          std::vector<proc::cmd_t> prep_cmds;
          bool exclude_global_prep = app_node.value("exclude-global-prep-cmd", false);
          if (!exclude_global_prep) {
            prep_cmds.reserve(config::sunshine.prep_cmds.size());
            for (auto &prep_cmd : config::sunshine.prep_cmds) {
              auto do_cmd = parse_env_val(this_env, prep_cmd.do_cmd);
              auto undo_cmd = parse_env_val(this_env, prep_cmd.undo_cmd);
              prep_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(prep_cmd.elevated)
              );
            }
          }
          if (app_node.contains("prep-cmd") && app_node["prep-cmd"].is_array()) {
            for (auto &prep_node : app_node["prep-cmd"]) {
              std::string do_cmd = parse_env_val(this_env, prep_node.value("do", ""));
              std::string undo_cmd = parse_env_val(this_env, prep_node.value("undo", ""));
              bool elevated = prep_node.value("elevated", false);
              prep_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(elevated)
              );
            }
          }

          // Build the list of pause/resume commands.
          std::vector<proc::cmd_t> state_cmds;
          bool exclude_global_state_cmds = app_node.value("exclude-global-state-cmd", false);
          if (!exclude_global_state_cmds) {
            state_cmds.reserve(config::sunshine.state_cmds.size());
            for (auto &state_cmd : config::sunshine.state_cmds) {
              auto do_cmd = parse_env_val(this_env, state_cmd.do_cmd);
              auto undo_cmd = parse_env_val(this_env, state_cmd.undo_cmd);
              state_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(state_cmd.elevated)
              );
            }
          }
          if (app_node.contains("state-cmd") && app_node["state-cmd"].is_array()) {
            for (auto &prep_node : app_node["state-cmd"]) {
              std::string do_cmd = parse_env_val(this_env, prep_node.value("do", ""));
              std::string undo_cmd = parse_env_val(this_env, prep_node.value("undo", ""));
              bool elevated = prep_node.value("elevated", false);
              state_cmds.emplace_back(
                std::move(do_cmd),
                std::move(undo_cmd),
                std::move(elevated)
              );
            }
          }

          // Build the list of detached commands.
          std::vector<std::string> detached;
          if (app_node.contains("detached") && app_node["detached"].is_array()) {
            for (auto &detached_val : app_node["detached"]) {
              detached.emplace_back(parse_env_val(this_env, detached_val.get<std::string>()));
            }
          }

          // Process other fields.
          if (app_node.contains("output"))
            ctx.output = parse_env_val(this_env, app_node.value("output", ""));
          std::string name = parse_env_val(this_env, app_node.value("name", ""));
          if (app_node.contains("cmd"))
            ctx.cmd = parse_env_val(this_env, app_node.value("cmd", ""));
#ifdef __linux__
          if (app_node.value("source","") == "catalog" && app_node.value("catalog-source-id","") == "eden" &&
              app_node.value("catalog-launch",nlohmann::json::object()).is_object()) {
            const auto record = app_node.value("catalog-record-id","");
            const auto target = record.substr(record.rfind(':')+1);
            if (library_catalog::valid_digest(target) && ctx.cmd == library_catalog::eden_command(target))
              ctx.catalog_file_binding = app_node.value("catalog-eden-file",nlohmann::json(nullptr)).dump();
          } else if (app_node.value("source","") == "catalog") {
            const auto owner = app_node.value("catalog-source-id","");
            const auto binding = app_node.find("catalog-local-game");
            const auto launch = app_node.value("catalog-launch",nlohmann::json::object());
            const auto target = library_catalog::field_text(launch,"target");
            if ((owner == "rom-folders" || owner == "linux-game-shortcuts") && binding != app_node.end() &&
                library_catalog::field_text(*binding,"source")==owner && library_catalog::valid_digest(target) &&
                app_node.value("catalog-record-id","")==owner+":"+target && ctx.cmd==library_catalog::local_games::command(target))
              ctx.catalog_file_binding = binding->dump();
          }
#endif
          if (app_node.contains("working-dir")) {
            ctx.working_dir = parse_env_val(this_env, app_node.value("working-dir", ""));
    #ifdef _WIN32
            // The working directory, unlike the command itself, should not be quoted.
            boost::erase_all(ctx.working_dir, "\"");
            ctx.working_dir += '\\';
    #endif
          }
          if (app_node.contains("image-path"))
            ctx.image_path = parse_env_val(this_env, app_node.value("image-path", ""));

          ctx.elevated = app_node.value("elevated", false);
          ctx.auto_detach = app_node.value("auto-detach", true);
          ctx.wait_all = app_node.value("wait-all", true);
          ctx.exit_timeout = std::chrono::seconds { app_node.value("exit-timeout", 5) };
          set_launch_as(ctx, normalize_launch_as(app_node));
          ctx.close_desktop_steam_for_private = app_node.value("close-desktop-steam-for-private", false);
          // Strict: only JSON true. A string, number or null leaves the app as it was.
          if (const auto leave = app_node.find(std::string {prelaunch::k_app_key}); leave != app_node.end()) {
            ctx.leave_game_mode_before_launch = leave->is_boolean() && leave->get<bool>();
            if (!leave->is_boolean()) {
              BOOST_LOG(warning) << "App [" << ctx.name << "] has a non-boolean [" << prelaunch::k_app_key << "]; it stays off";
            }
          }
          ctx.desktop_steam_lifetime = normalize_desktop_steam_lifetime(app_node.value("desktop-steam-lifetime", "inherit"));
          ctx.scale_factor = app_node.value("scale-factor", 100);
          ctx.use_app_identity = app_node.value("use-app-identity", false);
          ctx.per_client_app_identity = app_node.value("per-client-app-identity", false);
          ctx.allow_client_commands = app_node.value("allow-client-commands", true);
          ctx.terminate_on_pause = app_node.value("terminate-on-pause", false);
          ctx.gamepad = app_node.value("gamepad", "");
          ctx.steam_appid = app_node.value("steam-appid", "");
          ctx.steam_launch_mode = proc::normalize_steam_launch_mode(app_node.value("steam-launch-mode", "direct"));
          ctx.game_category = app_node.value("game-category", "");
          ctx.catalog_metadata = library_catalog::saved_metadata(app_node);
          ctx.catalog_record_id = library_catalog::field_text(app_node, "catalog-record-id");
          if (library_catalog::field_text(app_node, "catalog-source-id") == "rom-folders" && !ctx.catalog_record_id.empty()) {
            const auto rom = app_node.find("catalog-rom");
            if (rom != app_node.end() && rom->is_object()) {
              ctx.artwork_rom_system = library_catalog::field_text(*rom, "system");
              ctx.artwork_rom_edition = library_catalog::field_text(*rom, "edition");
            }
          }
          ctx.source = app_node.value("source", ctx.steam_appid.empty() ? "manual" : "steam");
          ctx.lutris_runner = app_node.value("lutris-runner", "");
          ctx.emulator = app_node.value("emulator", "");
          ctx.rom_path = app_node.value("rom-path", "");
          ctx.rom_folder = app_node.value("rom-folder", "");
          ctx.heroic_app_name = app_node.value("heroic-app-name", "");
          ctx.heroic_store = json_string_member_or(app_node, "heroic-store");
          ctx.heroic_runner = json_string_member_or(app_node, "heroic-runner");
          ctx.heroic_install = json_string_member_or(app_node, "heroic-install");
          ctx.heroic_platform = json_string_member_or(app_node, "heroic-platform");
          ctx.epic_identity = {json_string_member_or(app_node, "epic-namespace"),
            json_string_member_or(app_node, "epic-item-id"), json_string_member_or(app_node, "epic-artifact-id")};
          ctx.lutris_install = app_node.value("lutris-install", "");
          ctx.lutris_slug = app_node.value("lutris-slug", "");
          ctx.last_launched = app_node.value("last-launched", (int64_t)0);
          if (app_node.contains("genres") && app_node["genres"].is_array()) {
            for (const auto &g : app_node["genres"]) {
              if (g.is_string()) ctx.genres.push_back(g.get<std::string>());
            }
          }
          if (app_node.contains("env") && app_node["env"].is_object()) {
            for (auto &[key, val] : app_node["env"].items()) {
              if (val.is_string()) ctx.env_vars[key] = val.get<std::string>();
            }
          }

          // Calculate a unique application id.
          auto possible_ids = calculate_app_id(name, ctx.image_path, i++);
          if (ids.count(std::get<0>(possible_ids)) == 0) {
            ctx.id = std::get<0>(possible_ids);
          } else {
            ctx.id = std::get<1>(possible_ids);
          }
          ids.insert(ctx.id);

          ctx.name = std::move(name);
          ctx.global_prep_cmd_count = exclude_global_prep ? 0 : config::sunshine.prep_cmds.size();
          ctx.global_state_cmd_count = exclude_global_state_cmds ? 0 : config::sunshine.state_cmds.size();
          ctx.prep_cmds = std::move(prep_cmds);
          ctx.state_cmds = std::move(state_cmds);
          ctx.detached = std::move(detached);
          normalize_steam_big_picture_app(ctx);
          normalize_steam_library_app(ctx);

          apps.emplace_back(std::move(ctx));
        }

        fail_count = 0;
      } catch (std::exception &e) {
        BOOST_LOG(error) << "Error happened during app loading: "sv << e.what();

        fail_count += 1;

        if (fail_count >= 3) {
          // No hope for recovering
          BOOST_LOG(warning) << "Couldn't parse/migrate apps.json properly! Apps will not be loaded."sv;
          break;
        }

        BOOST_LOG(warning) << "App format is still invalid! Trying to re-migrate the app list..."sv;

        // Always try migrating from scratch when error happened
        tree["version"] = 0;

        try {
          migrate(tree, file_name);
        } catch (std::exception &e) {
          BOOST_LOG(error) << "Error happened during migration: "sv << e.what();
          break;
        }

        this_env = current_environment();
        ids.clear();
        apps.clear();
        i = 0;

        continue;
      }

      break;
    } while (fail_count < 3);

    if (fail_count > 0) {
      BOOST_LOG(warning) << "No applications configured, adding fallback Desktop entry.";
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = FALLBACK_DESKTOP_UUID; // Placeholder UUID
      ctx.name = "Desktop (fallback)";
      ctx.image_path = parse_env_val(this_env, "desktop-alt.png");
      set_launch_as(ctx, "desktop_display");
      ctx.scale_factor = 100;
      ctx.use_app_identity = false;
      ctx.per_client_app_identity = false;
      ctx.allow_client_commands = false;
      ctx.terminate_on_pause = false;

      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false; // Desktop doesn't have a specific command to wait for
      ctx.exit_timeout = 5s;

      // Calculate unique ID
      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        // Avoid using index to generate id if possible
        ctx.id = std::get<0>(possible_ids);
      } else {
        // Fallback to include index on collision
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }

    // Virtual Display entry
  #ifdef _WIN32
    if (vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = VIRTUAL_DISPLAY_UUID;
      ctx.name = "Virtual Display";
      ctx.image_path = parse_env_val(this_env, "virtual_desktop.png");
      set_launch_as(ctx, "host_virtual_display");
      ctx.scale_factor = 100;
      ctx.use_app_identity = false;
      ctx.per_client_app_identity = false;
      ctx.allow_client_commands = false;
      ctx.terminate_on_pause = false;

      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false;
      ctx.exit_timeout = 5s;

      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        // Avoid using index to generate id if possible
        ctx.id = std::get<0>(possible_ids);
      }
      else {
        // Fallback to include index on collision
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }
  #elif defined(__linux__)
    // Linux virtual display entry — shown when any virtual display backend is available
    if (isLinuxVDisplayAvailable()) {
      proc::ctx_t ctx;
      ctx.idx = std::to_string(i);
      ctx.uuid = VIRTUAL_DISPLAY_UUID;
      ctx.name = "Virtual Display";
      ctx.image_path = parse_env_val(this_env, "virtual_desktop.png");
      set_launch_as(ctx, "host_virtual_display");
      ctx.scale_factor = 100;
      ctx.use_app_identity = false;
      ctx.per_client_app_identity = false;
      ctx.allow_client_commands = false;
      ctx.terminate_on_pause = false;

      ctx.elevated = false;
      ctx.auto_detach = true;
      ctx.wait_all = false;
      ctx.exit_timeout = 5s;

      auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
      if (ids.count(std::get<0>(possible_ids)) == 0) {
        ctx.id = std::get<0>(possible_ids);
      }
      else {
        ctx.id = std::get<1>(possible_ids);
      }
      ids.insert(ctx.id);

      apps.emplace_back(std::move(ctx));
    }
  #endif

    if (config::input.enable_input_only_mode) {
      // Input Only entry
      {
        proc::ctx_t ctx;
        ctx.idx = std::to_string(i);
        ctx.uuid = REMOTE_INPUT_UUID;
        ctx.name = "Remote Input";
        ctx.image_path = parse_env_val(this_env, "input_only.png");
        set_launch_as(ctx, "host_default");
        ctx.scale_factor = 100;
        ctx.use_app_identity = false;
        ctx.per_client_app_identity = false;
        ctx.allow_client_commands = false;
        ctx.terminate_on_pause = true; // There's no need to keep an active input only session ongoing

        ctx.elevated = false;
        ctx.auto_detach = true;
        ctx.wait_all = true;
        ctx.exit_timeout = 5s;

        auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        }
        else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        ids.insert(ctx.id);

        input_only_app_id_str = ctx.id;
        input_only_app_id = util::from_view(ctx.id);

        apps.emplace_back(std::move(ctx));
      }

      // Terminate entry
      {
        proc::ctx_t ctx;
        ctx.idx = std::to_string(i);
        ctx.uuid = TERMINATE_APP_UUID;
        ctx.name = "Terminate";
        ctx.image_path = parse_env_val(this_env, "terminate.png");
        set_launch_as(ctx, "host_default");
        ctx.scale_factor = 100;
        ctx.use_app_identity = false;
        ctx.per_client_app_identity = false;
        ctx.allow_client_commands = false;
        ctx.terminate_on_pause = false;

        ctx.elevated = false;
        ctx.auto_detach = true;
        ctx.wait_all = true;
        ctx.exit_timeout = 5s;

        auto possible_ids = calculate_app_id(ctx.name, ctx.image_path, i++);
        if (ids.count(std::get<0>(possible_ids)) == 0) {
          // Avoid using index to generate id if possible
          ctx.id = std::get<0>(possible_ids);
        }
        else {
          // Fallback to include index on collision
          ctx.id = std::get<1>(possible_ids);
        }
        // ids.insert(ctx.id);

        terminate_app_id_str = ctx.id;
        terminate_app_id = util::from_view(ctx.id);

        apps.emplace_back(std::move(ctx));
      }
    }

    return proc::proc_t {
      std::move(this_env),
      std::move(apps)
    };
  }

  void refresh(const std::string &file_name, bool needs_terminate) {
    if (needs_terminate) {
      proc.terminate(false, false);
    }

  #ifdef _WIN32
    size_t fail_count = 0;
    while (fail_count < 5 && vDisplayDriverStatus != VDISPLAY::DRIVER_STATUS::OK) {
      initVDisplayDriver();
      if (vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
        break;
      }

      fail_count += 1;
      std::this_thread::sleep_for(1s);
    }
  #endif

    proc.reload_configuration_from_file(file_name);
  }
}  // namespace proc
