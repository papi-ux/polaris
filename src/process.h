/**
 * @file src/process.h
 * @brief Declarations for the startup and shutdown of the apps started by a streaming Session.
 */
#pragma once

#include "process_app_identity.h"

#ifndef __kernel_entry
  #define __kernel_entry
#endif

#ifndef BOOST_PROCESS_VERSION
  #define BOOST_PROCESS_VERSION 1
#endif

// standard includes
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#ifdef __linux__
  #include <sys/types.h>
  #include <unistd.h>
#endif

// lib includes
#include <boost/process/v1/child.hpp>
#include <boost/process/v1/group.hpp>
#include <boost/process/v1/environment.hpp>
#include <boost/process/v1/search_path.hpp>
#include <boost/property_tree/ptree.hpp>
#include <nlohmann/json.hpp>

// local includes
#include "capture_generation.h"
#include "prelaunch_transition.h"
#include "app_launch_as.h"
#include "config.h"
#include "steam_lifetime.h"
#ifdef __linux__
#include "platform/linux/steam_title_process.h"
#include "platform/linux/session_manager.h"
#endif
#include "platform/linux/epic_process.h"
#include "epic_library.h"
#include "emulator_library.h"
#include "game_library_scanner.h"
#include "audio.h"
#include "platform/common.h"
#include "rtsp.h"
#include "utility.h"

#ifdef _WIN32
  #include "platform/windows/virtual_display.h"
#endif

#define VIRTUAL_DISPLAY_UUID "8902CB19-674A-403D-A587-41B092E900BA"
#define FALLBACK_DESKTOP_UUID "EAAC6159-089A-46A9-9E24-6436885F6610"
#define REMOTE_INPUT_UUID "8CB5C136-DA67-4F99-B4A1-F9CD35005CF4"
#define TERMINATE_APP_UUID "E16CBE1B-295D-4632-9A76-EC4180C857D3"

namespace input { class retained_gamepad_t; }

namespace library_catalog { struct state; }

namespace proc {
  using file_t = util::safe_ptr_v2<FILE, int, fclose>;

#ifdef __linux__
  struct steam_big_picture_guard_runtime_t;
  struct steam_big_picture_guard_snapshot_t;

  struct retained_steam_shutdown_t {
    std::string command;
    std::string pipe_path;
    std::string remote_path;
    std::string working_dir;
    boost::process::v1::environment env;
    std::chrono::seconds timeout {0};
  };

  struct pidfd_handle_t {
    pid_t pid = -1;
    int fd = -1;

    pidfd_handle_t() = default;
    pidfd_handle_t(pid_t process_id, int descriptor): pid(process_id), fd(descriptor) {}
    pidfd_handle_t(const pidfd_handle_t &) = delete;
    pidfd_handle_t &operator=(const pidfd_handle_t &) = delete;
    pidfd_handle_t(pidfd_handle_t &&other) noexcept: pid(other.pid), fd(other.fd) {
      other.pid = -1;
      other.fd = -1;
    }
    pidfd_handle_t &operator=(pidfd_handle_t &&other) noexcept {
      if (this != &other) {
        if (fd >= 0) {
          ::close(fd);
        }
        pid = other.pid;
        fd = other.fd;
        other.pid = -1;
        other.fd = -1;
      }
      return *this;
    }
    ~pidfd_handle_t() {
      if (fd >= 0) {
        ::close(fd);
      }
    }
  };
#endif

#ifdef _WIN32
  extern VDISPLAY::DRIVER_STATUS vDisplayDriverStatus;
#endif

  inline constexpr std::string_view STEAM_LAUNCH_MODE_DIRECT = "direct";
  inline constexpr std::string_view STEAM_LAUNCH_MODE_BIG_PICTURE = "big-picture";

  std::string normalize_steam_launch_mode(std::string mode);
  bool is_valid_steam_launch_mode(std::string_view mode);
  bool steam_launch_mode_is_big_picture(std::string_view mode);

  std::string legacy_basis(const nlohmann::json &entry);
  std::string launch_as_from_legacy(const nlohmann::json &entry);
  std::string normalize_launch_as(const nlohmann::json &entry);
  void write_launch_as(nlohmann::json &entry, std::string_view value);
  void set_launch_as(struct ctx_t &ctx, std::string value);

  /// The Steam shutdown undo a generated Steam app carries, in the form parse() keeps it, so that
  /// nothing has to be upgraded each time apps.json is read.
  std::string canonical_steam_shutdown_undo();

  /// Desktop Steam outlives a transient streaming generation. Keep its display,
  /// audio and gamepad routing, but remove private and generation ownership.
  boost::process::v1::environment desktop_steam_environment(boost::process::v1::environment env);

  struct launch_as_availability_t {
    bool available = true;
    std::string reason;
  };

#if defined(__linux__)
  struct launch_selection_request_t {
    std::string client_named_selection;
    std::string requested_selection;
    bool mirror_desktop = false;
    bool launch_virtual_display = false;
    bool virtual_display_user_locked = false;
    bool watch_only = false;
  };
  launch_selection_request_t launch_selection_request_from_session(const rtsp_stream::launch_session_t &session);

  struct launch_selection_t {
    std::string selection;
    bool pinned = false;
    int refusal = 0;
  };
  launch_selection_t resolve_launch_selection_for_app(const struct ctx_t &app, const launch_selection_request_t &request);

  /// After app precedence resolves, before display creation; no-op for other modes/watchers.
  int prepare_host_virtual_capture_for_launch(const ctx_t &app, const launch_selection_t &selection, bool watch_only);
  int refuse_app_launch_as_before_launch(const struct ctx_t &app, const launch_selection_request_t &request);
  int refuse_app_launch_as_unavailable(const struct ctx_t &app, std::string reason);

  /**
   * @brief #204: an app's leave-Game-Mode step for one authorised, reserved launch.
   *
   * Every admitted entry calls this after it has authorised the request and holds the launch
   * reservation, and before Launch as, app display semantics and the launch's own mode decision.
   * An app with the setting off returns at once, so default launches are unchanged. A refusal is
   * recorded with launch_failure before it returns. The caller reconciles the host's Game Mode
   * state again after any outcome other than not_needed for an app that is off.
   *
   * @param expected_selection The exact topology the client resolved, when it sent one.
   */
  prelaunch::outcome_t prelaunch_for_admitted_launch(
    prelaunch::entry_e entry,
    const struct ctx_t &app,
    const std::string &client_uuid,
    std::uint64_t lifecycle_generation,
    std::string_view expected_selection,
    std::function<bool()> cancelled
  );
  /// #204: a fresh look, right before a restore, at what else is on the host; reason on true.
  bool prelaunch_other_sessions_now(std::string &reason);
  /// Tests answer the post-switch capture readiness of a selection; empty returns to the host check.
  void set_prelaunch_capture_ready_for_tests(std::function<bool(std::string_view, std::string &)> ready);

  launch_as_availability_t launch_as_availability(const struct ctx_t &app);

  struct desktop_launch_safety_policy_t {
    bool desktopSteamActive = false;
    bool physicalDisplayRisk = false;
    bool canLaunchPrivateStream = true;
    bool canMirrorDesktop = false;
    bool canForceCloseDesktopSteamForPrivateStream = false;
    std::string recommendedAction;
    std::string privateStreamUnavailableReason;
    std::string forcePrivateStreamLabel;
  };

  /// What a launch on a host in Steam Game Mode is told: nothing to choose, the stream shows that screen.
  desktop_launch_safety_policy_t game_mode_launch_safety_policy();

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy(
    bool private_stream_requested,
    bool mirror_desktop_explicit,
    bool force_private_after_desktop_steam_shutdown,
    const struct ctx_t &app,
    bool desktop_steam_active,
    bool active_desktop_game
  );
  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_after_shutdown(
    const struct ctx_t &app,
    bool active_desktop_game
  );

  nlohmann::json desktop_launch_safety_policy_to_json(const desktop_launch_safety_policy_t &policy);
  bool streaming_launch_requests_private_family(
    bool headless_mode,
    bool use_cage_compositor,
    std::string_view stream_mode,
    std::string_view private_runtime
  );
  bool desktop_steam_client_active();
  bool request_desktop_steam_shutdown_for_private_stream();
  bool ensure_steam_client_quiescent_for_doctor();
  void apply_app_display_semantics(
    const struct ctx_t &app,
    rtsp_stream::launch_session_t &launch_session
  );
  bool resolved_reconnect_cadence_allowed(
    bool launch_owns_refresh_rate,
    int requested_fps,
    int active_fps,
    bool exact_private_refresh_reapply_will_run
  );
#endif

  /**
   * @brief What a launch does once its encoder probe has run.
   */
  enum class launch_probe_outcome_e {
    proceed,  ///< The probe passed and the encoder serves the session.
    continue_despite_failure,  ///< ignore_encoder_probe_failure lets the launch go on.
    refuse_no_encoder,  ///< No encoder passed, or none the session may use: encoder_probe_failed.
    refuse_hdr,  ///< An encoder passed, and it offers no HDR to a launch that asks for it: encoder_offers_no_hdr.
  };

  /**
   * @brief Decide a launch once its encoder probe has run.
   *
   * @param matched Whether the probe passed and its encoder serves the session.
   * @param hdr_unservable Whether the probe passed and the one thing its encoder cannot serve is the
   *        HDR the launch asks for.
   * @param hdr_withheld_by_route Whether the selected encoder offers no HDR on this route
   *        (video::active_encoder_withholds_hdr()): Vulkan Video on Gamescope Stream, under Auto's
   *        policy, an explicit encoder = vulkan, or Vulkan Video chosen for the launch. Its HDR
   *        session is refused every time it is built, so ignoring the failure would start a stream
   *        that never shows a frame.
   * @param may_ignore_failure Whether ignore_encoder_probe_failure applies to this launch.
   */
  launch_probe_outcome_e launch_probe_outcome(
    bool matched,
    bool hdr_unservable,
    bool hdr_withheld_by_route,
    bool may_ignore_failure
  );

#if defined(POLARIS_TESTS) && defined(__linux__)

  bool should_reprobe_deferred_cage_encoder_for_tests(
    bool use_cage_compositor,
    bool no_active_sessions_at_launch,
    bool encoder_selected
  );

  enum class steam_game_process_event_kind_e {
    none,
    started,
    stopped,
  };

  struct steam_game_process_event_t {
    steam_game_process_event_kind_e kind = steam_game_process_event_kind_e::none;
    std::string appid;
  };

  struct steam_big_picture_guard_transition_t {
    bool close_big_picture = false;
    bool open_big_picture = false;
    std::size_t active_games = 0;
  };

  enum class steam_big_picture_guard_file_scenario_e {
    appended_lifecycle,
    close_dispatch_retry,
    open_dispatch_retry,
    teardown_while_closed,
    truncation_while_closed,
    replacement_with_stale_records_while_closed,
    replacement_before_watcher_start,
  };

  bool steam_big_picture_input_guard_enabled_for_tests(
    const struct ctx_t &app,
    bool use_cage_compositor,
    bool mirror_desktop,
    bool nested_wsi_session
  );
  std::string steam_big_picture_log_path_for_tests(
    const struct ctx_t &app,
    const boost::process::v1::environment &env
  );
  bool steam_big_picture_atomic_snapshot_survives_path_replacement_for_tests();
  bool steam_big_picture_pinned_stream_survives_path_replacement_for_tests();
  steam_game_process_event_t parse_steam_game_process_event_for_tests(std::string_view line);
  steam_big_picture_guard_transition_t apply_steam_big_picture_guard_event_for_tests(
    std::unordered_set<std::string> &active_appids,
    std::string_view line
  );
  std::vector<std::string> run_steam_big_picture_guard_file_scenario_for_tests(
    steam_big_picture_guard_file_scenario_e scenario
  );

  desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_for_tests(
    bool private_stream_requested,
    bool mirror_desktop_explicit,
    bool app_uses_steam,
    bool desktop_steam_active,
    bool active_desktop_game,
    bool force_private_after_desktop_steam_shutdown = false
  );

  struct steam_shutdown_quiescence_test_result_t {
    bool quiescent = false;
    std::size_t process_checks = 0;
    std::size_t fifo_checks = 0;
    std::chrono::milliseconds elapsed {0};
  };

  steam_shutdown_quiescence_test_result_t run_steam_shutdown_quiescence_scenario_for_tests(
    const std::vector<bool> &process_active_observations,
    const std::vector<bool> &fifo_listener_observations,
    std::chrono::milliseconds timeout,
    std::chrono::milliseconds poll_interval
  );

  enum class retained_steam_shutdown_scenario_e {
    listener_absent,
    helper_missing,
    dispatch_error,
    dispatch_timeout,
    delivery_failed_listener_retained,
    target_exited_during_delivery,
    delivered_and_released,
    delivered_release_timeout,
    retry_after_helper_failure_then_listener_released,
  };

  struct retained_steam_shutdown_test_result_t {
    bool complete = false;
    bool retained = false;
    std::size_t attempts = 0;
    std::size_t listener_checks = 0;
    std::size_t dispatch_calls = 0;
    std::size_t release_waits = 0;
  };

  retained_steam_shutdown_test_result_t run_retained_steam_shutdown_scenario_for_tests(
    retained_steam_shutdown_scenario_e scenario
  );

  struct private_steam_graceful_shutdown_test_result_t {
    bool root_exited = false;
    std::size_t app_stop_calls = 0;
    std::size_t app_wait_calls = 0;
    std::size_t request_calls = 0;
    std::size_t wait_calls = 0;
  };

  private_steam_graceful_shutdown_test_result_t run_private_steam_graceful_shutdown_scenario_for_tests(
    bool app_stop_dispatched,
    bool app_quiescent,
    bool request_dispatched,
    bool exact_root_exited
  );
  std::optional<std::string> steam_instance_pipe_path_for_tests(
    const std::optional<std::string> &home_env,
    const std::optional<std::string> &account_home
  );
  std::optional<std::string> steam_remote_command_path_for_tests(
    const std::optional<std::string> &home_env,
    const std::optional<std::string> &account_home
  );

  bool desktop_steam_client_process_for_tests(std::string_view comm,
                                               std::string_view argv0_path,
                                               std::string_view cmdline,
                                               std::string_view status = {},
                                               std::string_view environ = {});
  bool desktop_steam_proc_open_error_fails_closed_for_tests();
  bool desktop_steam_proc_enumeration_error_fails_closed_for_tests();
  bool desktop_steam_proc_read_error_fails_closed_for_tests(pid_t forced_pid);
  bool desktop_steam_proc_environ_read_error_fails_closed_for_tests(pid_t forced_pid);
  bool desktop_steam_proc_scan_only_pid_for_tests(pid_t forced_pid);

  /**
   * @brief Desktop Steam as the launch routes see it, for tests.
   *
   * While one is installed, the desktop Steam check reports `running` instead of scanning /proc,
   * and request_desktop_steam_shutdown_for_private_stream() counts each call in `close_requests`.
   * Past its Game Mode guard, that request closes this stand-in when `closes_when_asked` is set,
   * and never runs `steam -shutdown`. Shared by every thread, because a route answers on its
   * server's thread.
   */
  struct desktop_steam_double_t {
    std::atomic<bool> running {true};
    std::atomic<bool> closes_when_asked {false};
    std::atomic<int> close_requests {0};
  };

  /// Installs `steam` as desktop Steam, or the real check again when it is nullptr.
  void set_desktop_steam_double_for_tests(desktop_steam_double_t *steam);
  bool steam_instance_pipe_listener_active_for_tests(const std::string &pipe_path);
  bool doctor_steam_shutdown_required_for_tests(
    bool desktop_steam_active,
    bool steam_singleton_active
  );
  std::optional<std::string> resolve_nested_gamescope_session_target_for_tests(
    bool gamescope_stream_session,
    const struct ctx_t &app
  );
  /// Whether this launch's private runtime gets Steam integration (gamescope --steam, #800).
  bool private_runtime_steam_integration_for_tests(const struct ctx_t &app);

  bool cage_mangohud_allowed_for_session_for_tests(const struct ctx_t &app,
                                                   bool use_cage_compositor,
                                                   bool requested_headless);
  bool should_skip_steam_shutdown_undo_after_cage_cleanup_for_tests(
    const config::prep_cmd_t &cmd,
    bool use_cage_compositor
  );
  bool should_skip_steam_stop_undo_in_game_mode_for_tests(
    const config::prep_cmd_t &cmd,
    bool game_mode_session_live
  );
  std::string game_mode_title_to_remember_for_tests(
    std::string_view appid,
    bool game_mode_session_live,
    bool already_running
  );
  std::vector<std::string> game_mode_detached_commands_for_tests(
    const std::vector<std::string> &detached,
    const std::string &appid,
    bool title_already_open
  );
  bool should_close_game_mode_title_for_tests(
    std::string_view launched_appid,
    bool game_mode_session_live,
    bool session_ended_on_request
  );
#ifdef __linux__
  bool game_mode_replaced_paused_topology_for_tests(
    bool game_mode_session_live,
    std::string_view requested_topology,
    std::string_view paused_topology
  );
#endif
  bool should_forward_steam_shutdown_undo_without_launch_for_tests(
    const struct ctx_t &app,
    const config::prep_cmd_t &cmd,
    bool use_cage_compositor
  );
  bool should_terminate_session_owned_steam_before_cage_stop_for_tests(
    const struct ctx_t &app,
    bool use_cage_compositor,
    bool cage_running,
    bool session_owned_steam_client_active,
    bool unowned_steam_client_active,
    bool ownership_capture_complete
  );
  bool should_request_session_owned_steam_graceful_shutdown_for_tests(
    bool ownership_capture_complete,
    std::size_t root_count,
    std::size_t launcher_root_count,
    std::size_t unowned_count,
    bool request_available
  );
  bool terminate_session_owned_steam_app_lineage_for_tests(
    const struct ctx_t &app,
    std::string_view session_instance_id
  );

  /// How a private Steam app lineage stop went.
  struct private_steam_app_stop_test_result_t {
    bool drained = false;
    std::string path;  ///< exited_before_stop, close_request, sigterm or sigkill; empty when it failed
    int windows_asked = 0;
  };

  /// The lineage stop with its close requester and timeouts supplied, and no shared budget.
  private_steam_app_stop_test_result_t stop_session_owned_steam_app_lineage_for_tests(
    const struct ctx_t &app,
    std::string_view session_instance_id,
    std::function<int(pid_t)> request_close,
    std::chrono::milliseconds close_timeout,
    std::chrono::milliseconds sigterm_timeout,
    std::chrono::milliseconds sigterm_after_close_timeout
  );
  /// Everything the ordered private Steam stop may wait for in all.
  std::chrono::milliseconds private_steam_stop_budget_for_tests();
  /// The share of that budget a stage may wait, given what is left.
  std::chrono::milliseconds private_steam_stop_budget_clamp_for_tests(
    std::chrono::milliseconds remaining,
    std::chrono::milliseconds timeout
  );

  /// How a private app stop went.
  struct private_app_stop_test_result_t {
    bool acted = false;  ///< it found something of the session's to stop
    std::string path;  ///< exited_before_stop, close_request, sigterm or sigkill
    int windows_asked = 0;
    std::vector<std::string> launcher_paths;
    bool drained = false;
    std::chrono::milliseconds elapsed {};
    std::vector<pid_t> sigterm;  ///< every pid it sent SIGTERM
    std::vector<pid_t> sigkill;  ///< every pid it sent SIGKILL
    std::optional<pid_t> mount_first;  ///< the one pid of the mount it sent SIGTERM first
    std::vector<pid_t> mount_rest;  ///< the pids of the mount it sent SIGTERM after that wait
  };

  /**
   * @brief The private app stop against this host's processes, for a supervisor the test spawned.
   *
   * @param runtime_dir Where the Flatpak instance records are read from; a test gives one of its own.
   * @param timing_divisor Every wait of the phase is divided by it.
   * @param request_close Stands in for the X close request: it is given the test for a host pid
   *        whose window would be asked, and returns how many it asked.
   * @param held_image The retained AppImage whose mount is held out, as for an Epic private session.
   */
  private_app_stop_test_result_t stop_private_session_apps_for_tests(
    std::string_view session_instance_id,
    pid_t supervisor_pid,
    const std::filesystem::path &runtime_dir,
    bool immediate,
    int timing_divisor,
    std::function<int(const std::function<bool(pid_t)> &asks_host_pid)> request_close,
    const std::optional<std::filesystem::path> &held_image = std::nullopt
  );
  bool steam_launch_cmdline_matches_appid_for_tests(
    std::string_view cmdline,
    std::string_view appid
  );
  bool steam_shutdown_process_is_unowned_active_for_tests(
    std::string_view comm,
    std::string_view argv0_path,
    std::string_view cmdline,
    std::string_view status,
    std::string_view environ,
    std::string_view session_instance_id
  );
  bool isolated_session_environ_matches_for_tests(
    std::string_view environ,
    std::string_view session_instance_id
  );
  bool session_instance_environment_is_child_only_for_tests(
    std::string_view session_instance_id
  );
  std::optional<std::uint64_t> proc_start_time_from_stat_for_tests(std::string_view stat);
  bool proc_group_session_from_stat_matches_for_tests(std::string_view stat, pid_t process_group, pid_t session);
  bool steam_pidfd_capture_identity_matches_for_tests(
    std::optional<std::uint64_t> before,
    std::optional<std::uint64_t> after
  );
  bool terminate_gamescope_attached_clients_for_tests(
    const std::string &steam_appid,
    pid_t forced_reused_pid = -1,
    pid_t forced_unreadable_pid = -1,
    pid_t forced_empty_environ_pid = -1
  );
  bool terminate_pid_with_pidfd_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout
  );
  bool terminate_pid_with_pidfd_after_wait_entry_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout,
    std::atomic<bool> &wait_entered
  );
  bool terminate_pid_with_forced_zero_poll_eintr_for_tests(
    pid_t pid,
    std::chrono::milliseconds graceful_timeout,
    std::chrono::milliseconds kill_timeout,
    int forced_interruptions,
    std::chrono::milliseconds interruption_delay
  );
  bool terminate_exact_generation_processes_for_tests(std::string_view session_instance_id);
  bool terminate_exact_generation_processes_for_tests(std::string_view session_instance_id, std::chrono::milliseconds graceful_timeout);
  // The exact sweep with an Epic private session's cgroup fence (#582), and that fence for this process.
  bool terminate_fenced_exact_generation_processes_for_tests(
    std::string_view session_instance_id,
    const std::optional<std::string> &session_cgroup
  );
  std::string epic_private_session_cgroup_for_tests();
  std::string epic_private_startup_command_for_tests(const std::filesystem::path &launcher, const epic_library::installation_t &title,
    const std::string &game_cmd, bool appimage_under_isolation, const std::function<std::string(const std::string &)> &isolate);

  /// What one exact sweep returned, and what its report counted.
  struct exact_generation_sweep_test_result_t {
    bool complete = false;  ///< the sweep's own result
    bool capture_complete = false;
    bool sandboxes_remained = false;
    int outside_session_cgroup = 0;  ///< token bearers it left running outside the fence, each once
  };

  /// The exact sweep, fenced on @p session_cgroup if it has one (#582), with @p session_member_pid
  /// counted inside that fence and @p recorded_flatpak_sandboxes taken as the bwraps of a live
  /// Flatpak instance.
  exact_generation_sweep_test_result_t exact_generation_sweep_for_tests(
    std::string_view session_instance_id,
    const std::optional<std::string> &session_cgroup,
    pid_t session_member_pid = -1,
    const std::set<pid_t> &recorded_flatpak_sandboxes = {}
  );
  bool exact_generation_transient_capture_failure_retries_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  );
  bool exact_generation_persistent_capture_failure_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  );
  bool exact_generation_missing_post_capture_identity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_missing_identity_pid
  );
  bool exact_generation_mixed_capture_failures_fail_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_transient_pid,
    pid_t forced_hard_pid,
    int &capture_attempts
  );
  bool exact_generation_live_post_capture_ambiguity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  );
  bool exact_generation_unreadable_candidate_cannot_disappear_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  );
  bool exact_generation_missing_pre_capture_identity_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_ambiguous_pid,
    int &capture_attempts
  );
  bool exact_generation_owned_candidate_survives_other_retry_for_tests(
    std::string_view session_instance_id,
    pid_t forced_owned_pid,
    pid_t forced_transient_pid,
    int &capture_attempts
  );
  bool exact_generation_pidfd_esrch_retries_for_tests(
    std::string_view session_instance_id,
    pid_t forced_esrch_pid,
    int &capture_attempts
  );
  bool exact_generation_proc_enumeration_error_fails_closed_for_tests(
    std::string_view session_instance_id
  );
  bool exact_generation_unknown_ancestry_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_unknown_pid
  );
  bool exact_generation_post_capture_enumeration_error_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t captured_pid
  );
  bool exact_generation_reused_pid_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t reused_pid
  );
  bool exact_generation_pidfd_open_error_fails_closed_for_tests(
    std::string_view session_instance_id,
    pid_t forced_pid
  );
  bool isolated_session_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  );
  bool non_cage_detached_generation_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t direct_child_pid
  );
  bool non_cage_detached_capture_failure_retains_generation_for_tests(
    std::string_view session_instance_id,
    pid_t forced_capture_failure_pid
  );
  struct host_virtual_shutdown_test_result_t {
    bool prepared = false;
    bool stopped = false;
    bool completion_idle = false;
    bool authority_rejected = false;
    bool output_retained = false;
    bool generation_retained = false;
    bool launch_owner_retained = false;
    bool app_retained = false;
    bool child_alive = false;
    int destroy_calls = 0;
    int revert_calls = 0;
    bool child_reaped_before_destroy = false;
    bool retry_stopped = false;
    bool retry_output_removed = false;
    bool retry_context_retired = false;
    int retry_destroy_calls = 0;
  };
  host_virtual_shutdown_test_result_t host_virtual_shutdown_for_tests(
    std::string_view session_instance_id,
    pid_t child_pid,
    bool force_capture_failure,
    bool retry,
    bool wrong_owner = false,
    bool fail_first_destroy = false
  );

  bool non_cage_detached_partial_launch_cleanup_for_tests(
    std::string_view session_instance_id,
    pid_t prior_child_pid
  );
  bool terminate_session_owned_steam_before_cage_stop_for_tests(
    const struct ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id
  );
  bool terminate_session_owned_steam_with_forced_capture_failure_for_tests(
    const struct ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t forced_pid
  );
  bool terminate_session_owned_steam_with_pidfd_open_error_for_tests(
    const struct ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t forced_pid
  );
  bool terminate_session_owned_steam_with_post_capture_enumeration_error_for_tests(
    const struct ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t captured_pid
  );
  bool terminate_session_owned_steam_with_reused_pid_for_tests(
    const struct ctx_t &app,
    bool session_owned_cage,
    std::string_view session_instance_id,
    pid_t reused_pid
  );
  bool isolated_session_generation_blocks_launch_for_tests(bool session_owned_cage, bool generation_available);
  bool isolated_session_requires_exact_generation_cleanup_for_tests(
    bool session_owned_cage,
    bool has_detached_commands,
    bool has_main_command
  );
  bool unreadable_environ_latches_capture_for_tests(
    int read_error,
    std::optional<uid_t> real_uid,
    uid_t own_uid,
    std::optional<bool> descends_from_polaris
  );
  bool unreadable_environ_capture_failure_may_retry_for_tests(
    int read_error,
    std::optional<uid_t> real_uid,
    uid_t own_uid,
    std::optional<bool> descends_from_polaris
  );
  bool isolated_session_cleanup_resets_router_for_tests(
    bool session_owned_cage,
    bool generation_available,
    bool exact_cleanup_complete
  );
  bool isolated_session_stops_compositor_before_sweep_for_tests(bool session_owned_cage, bool gamescope_runtime);
  std::chrono::milliseconds isolated_session_sweep_grace_for_tests(
    bool compositor_stopped_first,
    bool apps_stopped_first,
    std::chrono::seconds exit_timeout
  );

  /// What one exact-generation capture found.
  struct exact_generation_snapshot_test_result_t {
    bool capture_complete = false;
    std::vector<pid_t> owned;
    std::vector<pid_t> flatpak_sandboxes;
    std::vector<pid_t> unattributed;  ///< every process that kept it from completing
    std::vector<std::string> reasons;  ///< why, in the same order
  };

  /// The exact capture, retries included, with @p recorded_flatpak_sandboxes taken as the bwraps
  /// of a live Flatpak instance.
  exact_generation_snapshot_test_result_t exact_generation_snapshot_for_tests(
    std::string_view session_instance_id,
    const std::set<pid_t> &recorded_flatpak_sandboxes
  );
  bool isolated_session_cleanup_clears_state_for_tests(
    bool session_owned_cage,
    bool generation_available,
    bool exact_cleanup_complete
  );
  bool isolated_session_uses_legacy_group_termination_for_tests(
    bool session_owned_cage,
    bool immediate
  );
  bool isolated_session_detaches_legacy_handles_for_tests(bool session_owned_cage);
#endif

  typedef config::prep_cmd_t cmd_t;

  /**
   * pre_cmds -- guaranteed to be executed unless any of the commands fail.
   * detached -- commands detached from Sunshine
   * cmd -- Runs indefinitely until:
   *    No session is running and a different set of commands it to be executed
   *    Command exits
   * working_dir -- the process working directory. This is required for some games to run properly.
   * cmd_output --
   *    empty    -- The output of the commands are appended to the output of sunshine
   *    "null"   -- The output of the commands are discarded
   *    filename -- The output of the commands are appended to filename
   */
  struct ctx_t {
    std::vector<cmd_t> prep_cmds;
    /// How many of prep_cmds came from the global list, which parsing puts ahead of the app's own.
    std::size_t global_prep_cmd_count = 0;
    std::vector<cmd_t> state_cmds;
    std::size_t global_state_cmd_count = 0;

    /**
     * Some applications, such as Steam, either exit quickly, or keep running indefinitely.
     *
     * Apps that launch normal child processes and terminate will be handled by the process
     * grouping logic (wait_all). However, apps that launch child processes indirectly or
     * into another process group (such as UWP apps) can only be handled by the auto-detach
     * heuristic which catches processes that exit 0 very quickly, but we won't have proper
     * process tracking for those.
     *
     * For cases where users just want to kick off a background process and never manage the
     * lifetime of that process, they can use detached commands for that.
     */
    std::vector<std::string> detached;

    std::string idx;
    std::string uuid;
    std::string name;
    std::string cmd;
    std::string working_dir;
    std::string output;
    std::string image_path;
    std::string id;
    std::string gamepad;
    std::string steam_appid;
    std::string steam_launch_mode = std::string {STEAM_LAUNCH_MODE_DIRECT};
    std::string game_category;  // "fast_action", "cinematic", "desktop", "vr", or ""
    std::string source;         // "steam", "lutris", "heroic", or "manual"
    std::string lutris_runner;  // Lutris runner id persisted at import ("wine", "linux", ...), or ""
#ifdef __linux__
    std::string catalog_file_binding;  ///< Reviewed private game binding for the selected catalog launcher.
#endif
    std::string emulator;       // ROM folder imports: the emulator preset id ("eden") or "custom", or ""
    std::string rom_path;       // ROM folder imports: the game file the entry launches, or ""
    std::string rom_folder;     // ROM folder imports: the library_sources.json id of the folder it came from, or ""
    std::string heroic_app_name;  // Heroic imports: Heroic's id for the game, or "" on the entry that opens Heroic
    std::string heroic_store;
    std::string heroic_runner;
    std::string heroic_install;
    std::string heroic_platform;  // Saved from the reviewed installation, independent of the player's catalog fields.
    epic_library::identity_t epic_identity;
    std::string lutris_install;   // Installation selected by the reviewed source.
    std::string lutris_slug;      // Lutris imports: the game's slug, or "" on the entry that opens Lutris
    std::vector<std::string> genres;
    std::string catalog_record_id, artwork_rom_system, artwork_rom_edition;
    nlohmann::json catalog_metadata; // Saved descriptive fields for the published library.
    std::map<std::string, std::string> env_vars;  // per-app environment variables
    int64_t last_launched = 0;  // unix timestamp (seconds since epoch)
    bool elevated = false;
    bool auto_detach = false;
    bool wait_all = false;
    std::string launch_as = "host_default";
    bool virtual_display = false;
    bool virtual_display_primary = false;
    bool desktop_mirror = false;
    // Per-app twin of the closeDesktopSteamForPrivate launch parameter: when
    // desktop Steam blocks a private launch of this app, shut it down and
    // proceed instead of refusing.
    bool close_desktop_steam_for_private = false;
    // #204, private and off by default: leave Steam Game Mode before this app's own private launch.
    // Only JSON true turns it on. This build has no session-switch adapter, so an enabled app on a
    // host in Game Mode is refused before anything changes.
    bool leave_game_mode_before_launch = false;
    std::string desktop_steam_lifetime = "inherit";
    bool use_app_identity = false;
    bool per_client_app_identity = false;
    bool allow_client_commands = false;
    bool terminate_on_pause = false;
    int  scale_factor = 0;
    std::chrono::seconds exit_timeout {};
  };

  /**
   * @brief Platform and runtime derived from a Lutris runner id.
   *
   * Nova composes its library metadata line from these ("Lutris · Windows ·
   * Wine") and renders nothing for an empty value, so unknown stays empty
   * rather than guessed: a wrong label is worse than no label.
   */
  struct launcher_identity_t {
    std::string platform;  ///< "linux", "windows", or "" when unknown.
    std::string runtime;   ///< "native", "wine", "proton", "steam", "umu", or "".
  };

  launcher_identity_t launcher_identity_from_lutris_runner(const std::string &runner);

  /**
   * @brief What a ROM folder entry is, for the client's badges.
   *
   * The console travels as a machine id plus a label and the emulator as a runtime id
   * plus a label, so a client that maps neither still renders "Nintendo Switch · Eden".
   */
  struct emulator_identity_t {
    std::string platform;        ///< "switch", "gamecube-wii", "wiiu", "psx", "ps2", "psp", "gba", or "".
    std::string platform_label;  ///< "Nintendo Switch" and friends, or "".
    std::string runtime;         ///< the emulator preset id, "custom", or "".
    std::string runtime_label;   ///< "Eden", "Custom emulator", or "".
  };

  emulator_identity_t launcher_identity_from_emulator(const std::string &emulator);

  /** @brief Optional platform/runtime fields served by the library API. */
  nlohmann::json launcher_metadata_for_app(const ctx_t &app, const game_library::heroic_runtime_snapshot_t &heroic);

  /**
   * @brief Whether an app opens Steam Big Picture itself rather than one game.
   *
   * The rule Polaris already applies to its Big Picture launch and cleanup handling: the
   * bundled "Steam Big Picture" name, or a command that targets Big Picture (steam
   * -gamepadui, steam://open/bigpicture) on an entry that is not a Steam game. Nova pairs
   * such an entry with a Space's Big Picture.
   */
  bool is_steam_big_picture_launcher(const ctx_t &app);

  /**
   * @brief Whether an app launches nothing of its own, which means it streams the desktop.
   *
   * No command, no detached command, no Steam app id, no ROM folder emulator or file, and no
   * library source other than a manual entry. Upgraded hosts keep an apps.json from before the
   * desktop-mirror flag, so their bundled Low Res Desktop never gained it; this still recognises
   * such an entry without matching its name.
   */
  bool launches_nothing(const ctx_t &app);

  /**
   * @brief Whether an entry is the Low Res Desktop sample as Polaris used to ship it, unchanged.
   *
   * New installs got it beside Desktop until 1.4.12. Its prep command sets an X11 output named
   * HDMI-1 to 1920x1080 with xrandr, which fails on nearly every host, and the library showed it as
   * the desktop tile because the entry named Desktop was left out. Only the untouched sample
   * counts: an entry someone renamed or gave commands of their own is theirs.
   */
  bool is_stock_low_res_desktop(const ctx_t &app);

  /**
   * @brief Whether an entry has no artwork to look up, and uses what Polaris ships instead.
   *
   * The four entries Polaris generates, anything that mirrors the desktop, and anything that launches
   * nothing. No provider has artwork for any of them, and looking one up by its title finds a
   * coincidental game rather than nothing: a search for Low Res Desktop finds Low Magic Age.
   *
   * The desktop-mirror flag alone misses upgraded hosts, whose apps.json predates it, so an entry that
   * launches nothing counts as well.
   */
  bool uses_bundled_utility_artwork(const ctx_t &app);

  /// Anchor a relative presentation path at its working directory without following links or removing parent traversals.
  std::filesystem::path artwork_read_path(const std::filesystem::path &path);

  /// The configured image for display. Numeric app identity always uses ctx_t::image_path.
  std::string presentation_image_path(const ctx_t &app);

  std::string artwork_launcher_record(const ctx_t &app);

  struct library_artwork_entry_t {
    std::string name;
    std::string image_path;
    std::string steam_appid;
    bool utility;
    bool game = false;
    std::string launcher, identity, rom_system, rom_edition;
  };
  using library_artwork_index_t = std::unordered_map<std::string, library_artwork_entry_t>;

  /**
   * @brief Whether an entry is one particular game rather than a launcher, an emulator or the desktop.
   *
   * A Steam app id, a ROM file, or the id a Heroic or Lutris import carries for its game says which
   * game an entry is. The entries that open Heroic, Lutris, an emulator or Big Picture carry none of
   * those, and neither does one that streams the desktop. A manual entry is taken at its word.
   * Anything that looks a game up by its title needs this: a launcher's name is an ordinary word, and
   * a catalogue finds some game that shares it (Heroic was given Heroic Dungeon's completion time).
   */
  bool is_one_game(const ctx_t &app, bool include_desktop_display = false);
  /// A saved game may use Desktop Display without being the Desktop utility itself.
  bool records_play_history(const ctx_t &app);
  bool can_use_mangohud_tool(const ctx_t &app);

  /**
   * @brief What an entry imported from a ROM folder runs with its emulator as installed now.
   *
   * Nothing for any other entry, a custom command template, an unknown emulator or a
   * command the player edited after import. The folder's own emulator file comes from
   * library_sources.json next to the apps file. A missing emulator comes back with an
   * empty command, and launch refuses it.
   */
  std::optional<emulator_library::entry_launch_t> resolve_emulator_entry_launch(const ctx_t &app);

  enum class session_stop_outcome_t {
    allowed,
    no_active_session,
    permission_denied,
    stop_in_progress,
    viewer_forbidden,
    uncontrolled_stream,
    other_owner,
    token_mismatch,
    session_changed,
  };

  struct session_stop_snapshot_t {
    session_stop_outcome_t outcome = session_stop_outcome_t::no_active_session;
    int running_app_id = 0;
    int active_sessions = 0;
    bool had_running_app = false;
    bool owned_by_client = false;
    rtsp_stream::session_role_e requester_role = rtsp_stream::session_role_e::none;
    bool stop_in_progress = false;
    bool token_available = false;
    std::string session_token;
    std::string game;
  };

  struct session_stop_result_t {
    session_stop_snapshot_t snapshot;
    bool stopped = false;
  };

  struct session_status_snapshot_t {
    session_stop_snapshot_t stop;
    int viewer_count = 0;
    std::string owner_unique_id;
    std::string owner_device_name;
    std::string game;
    std::string game_uuid;
    bool client_commands_enabled = false;
    bool mangohud_configured = false;
    bool virtual_display = false;
    bool display_mode_explicit = false;
    bool mirror_desktop = false;
    bool force_private_after_desktop_steam_shutdown = false;
    std::string requested_encoder_backend;
    std::string effective_encoder_backend;
    bool encoder_backend_explicit = false;
  };

  struct stream_stats_context_t {
    bool mangohud_configured = false;
    bool virtual_display = false;
    std::string game;
    std::string game_uuid;
  };

  session_stop_outcome_t evaluate_session_stop_request(
    bool can_launch,
    bool has_running_app,
    int active_sessions,
    bool owned_by_client,
    rtsp_stream::session_role_e requester_role,
    bool stop_in_progress,
    bool token_matches
  );
  bool session_token_matches_active(std::string_view expected_token, std::string_view active_token);
  bool session_stop_token_matches(
    bool require_exact_token,
    std::string_view expected_token,
    std::string_view active_token,
    const std::vector<std::string> &requester_rtsp_tokens
  );

  class session_lifecycle_gate_t {
  public:
    void begin_launch(const std::function<void()> &on_admitted = {});
    std::optional<std::uint64_t> capture_launch_generation() const;
    // Passive setup sampling: no waits, reservations or state changes.
    std::optional<std::uint64_t> try_idle_generation() const;
    bool try_begin_rtsp_launch();
    bool try_begin_rtsp_launch(std::uint64_t expected_generation,
                               const std::function<void()> &on_admitted = {});
    bool try_begin_rtsp_setup(std::uint64_t expected_generation);
    void finish_rtsp_setup();
    bool begin_stop(const std::function<void()> &cancel_launch = {},
                    const std::function<bool()> &admissible = {});
    bool begin_stop_if(const std::function<bool()> &condition);
    bool transition_launch_to_stop();
    void begin_snapshot();
    bool try_begin_snapshot();
    bool try_begin_snapshot_now(); // no condition-variable wait, including during launch/status
    void finish_snapshot();
    void finish_launch(const std::function<void()> &before_release = {});
    void finish_stop(bool committed = true,
                     std::atomic<const void *> *projection = nullptr,
                     const void *ticket_identity = nullptr);
    bool stop_in_progress() const;
    /// #204: closes admission for a restore to Game Mode that runs after this gate's lock is gone.
    /// Fails, changing nothing, while a launch or an RTSP setup is admitted; until released every
    /// launch and setup is refused (or, for begin_launch(), waits).
    bool try_fence_restore();
    void release_restore_fence();
    bool restore_fenced() const;

  private:
    enum class state_e {
      idle,
      launching,
      snapshotting,
      stopping,
    };

    mutable std::mutex _mutex;
    mutable std::condition_variable _changed;
    state_e _state = state_e::idle;
    bool _stop_waiting = false;
    bool _launch_to_stop_handoff = false;
    bool _last_stop_committed = false;
    bool _restore_fenced = false;
    std::uint32_t _rtsp_setups_in_flight = 0;
    std::uint64_t _generation = 1;
  };

  class session_snapshot_guard_t {
  public:
    explicit session_snapshot_guard_t(session_lifecycle_gate_t &gate);
    static session_snapshot_guard_t try_acquire(session_lifecycle_gate_t &gate);
    static session_snapshot_guard_t try_acquire_now(session_lifecycle_gate_t &gate);
    ~session_snapshot_guard_t();
    bool owns_snapshot() const;
    session_snapshot_guard_t(const session_snapshot_guard_t &) = delete;
    session_snapshot_guard_t &operator=(const session_snapshot_guard_t &) = delete;
    session_snapshot_guard_t(session_snapshot_guard_t &&other) noexcept;
    session_snapshot_guard_t &operator=(session_snapshot_guard_t &&) = delete;

  private:
    session_snapshot_guard_t() = default;
    session_lifecycle_gate_t *_gate = nullptr;
  };

  struct session_status_view_t {
    session_snapshot_guard_t guard;
    session_status_snapshot_t snapshot;
  };

  // Internal setup facts. No JSON projection or new launch restrictions belong here.
  struct epic_scan_result_t {
    epic_library::snapshot_t snapshot;
    platf::epic::capture_result_t capture;
    platf::epic::scan_state_t state {platf::epic::scan_state_t::required};
    std::uint64_t receipt_revision {0};
  };
  struct epic_setup_read_t {
    bool supported {false};
    platf::epic::setup_readiness_t facts;
    platf::epic::receipt_state_t receipt {platf::epic::receipt_state_t::required};
    platf::epic::scan_state_t last_scan {platf::epic::scan_state_t::required};
    std::string epoch;
    std::uint64_t revision {0}, receipt_revision {0};
    bool metadata_available {false};
  };

  class proc_t {
  public:
    // Called only by the authenticated host web console. No paired-client mutation route.
    std::pair<int, nlohmann::json> epic_session_control(const std::string &action = {},
      const std::string &session_id = {}, const std::string &revision = {}, bool confirmed = false);
    // Best-effort, in-memory original-file proof from authenticated official-provider discovery.
    platf::epic::capture_result_t remember_epic_launcher(
      platf::epic::capture_origin_t = platf::epic::capture_origin_t::provider_choice);
    epic_scan_result_t scan_epic_library(const std::vector<std::filesystem::path> &homes);
    epic_setup_read_t read_epic_setup(const std::optional<epic_library::identity_t> &title = {},
      platf::epic::prerequisite_state_t = platf::epic::prerequisite_state_t::unknown);
    std::pair<int, nlohmann::json> desktop_steam_control(const std::string &unique_id, bool can_launch,
      const std::string &action = {}, const std::string &revision = {}, bool confirm_game_quit = false);
    KITTY_DEFAULT_CONSTR_MOVE_THROW(proc_t)

    std::string display_name;
    capture_generation::identity_t capture_generation;
    std::string initial_display;
    std::string mode_changed_display;
    bool initial_hdr = false;
    bool virtual_display = false;
    bool allow_client_commands = false;
    int initial_color_range = 0;
    int initial_nvenc_tune = 0;
    std::string initial_encoder;
    bool initial_video_config_saved = false;
    // Session-scoped linux_display override bookkeeping (/launch streamMode):
    // host values saved by execute(), restored in terminate_impl after teardown.
    std::string initial_stream_mode;
    std::string initial_private_runtime;
    std::string initial_headless_swap_mode;
    std::string initial_streaming_output;
    std::string initial_primary_output;
    std::string initial_capture;
    bool initial_headless_mode = false;
    bool initial_use_cage_compositor = false;
    bool initial_prefer_gpu_native_capture = false;
    bool initial_auto_manage_displays = false;
    bool initial_linux_display_saved = false;

    proc_t(
      boost::process::v1::environment &&env,
      std::vector<ctx_t> &&apps
    );

    void launch_input_only(std::shared_ptr<rtsp_stream::launch_session_t> launch_session);
    bool launch_input_only_and_raise(std::shared_ptr<rtsp_stream::launch_session_t> launch_session);

    int execute(const ctx_t& _app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session);
    /// execute() under a reservation the caller already holds from try_begin_session_launch() (#204);
    /// the caller finishes it.
    int execute_admitted(const ctx_t& _app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session);
    /// #204: the transition generation the launched session committed, which its end must name.
    void bind_prelaunch_transition(std::uint64_t transition_generation);
    int execute_and_raise(const ctx_t& _app, std::shared_ptr<rtsp_stream::launch_session_t> launch_session,
                          const std::function<int()> &publish);
    int validate_resolved_profile_for_running_app(
      const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session,
      bool exact_private_refresh_reapply_will_run = false
    );
    bool raise_session_for_admitted_launch(std::shared_ptr<rtsp_stream::launch_session_t> launch_session);
    int prepare_capture_for_admitted_launch(const std::shared_ptr<rtsp_stream::launch_session_t> &launch_session);
    std::shared_ptr<void> cancel_capture_preparation_for_shutdown(
      const std::string &unique_id, std::string_view expected_token,
      bool can_launch, bool require_exact_token);
    std::optional<std::uint64_t> capture_session_launch_generation() const;
    bool try_begin_session_launch(std::uint64_t expected_generation);
    void finish_session_launch();
    bool try_begin_rtsp_setup(std::uint64_t expected_generation);
    void finish_rtsp_setup();
    std::unique_lock<std::recursive_mutex> acquire_session_lifecycle_lock() const;

    /**
     * @return `_app_id` if a process is running, otherwise returns `0`
     */
    int running();

    ~proc_t();

    std::vector<ctx_t> get_apps() const;
    std::vector<ctx_t> get_apps(const library_catalog::state &catalog) const;
    /// Published artwork inputs. Readers can resolve local posters during session teardown.
    std::shared_ptr<const library_artwork_index_t> library_artwork_index() const;
    std::optional<ctx_t> published_app_for_asset(std::string_view id, const library_catalog::state &catalog) const;
    std::string get_last_run_app_name();
    std::string get_running_app_uuid();
    /// The running generation's frozen app entry, unaffected by catalogue reloads.
    std::optional<ctx_t> running_app_context() const;
    /// Telemetry must not wait for launch/teardown to release application state.
    std::optional<stream_stats_context_t> try_stream_stats_context() const;
    std::string get_session_token();
    std::string get_session_owner_unique_id();
    std::shared_ptr<input::retained_gamepad_t> retained_gamepad_for_owner(const std::string &unique_id);
    std::string get_session_owner_device_name();
    bool is_session_owner(const std::string &unique_id);
    bool session_uses_virtual_display();
    bool session_requires_immediate_teardown_on_disconnect() const;
    bool session_allows_client_commands();
    void mark_client_session_report_recorded(const std::string &unique_id);
    bool client_session_report_recorded() const;
    bool session_display_mode_is_explicit() const;
    bool current_app_has_mangohud() const;
    void set_app_mangohud_configured(const std::string &uuid, const std::optional<std::string> &value);
    void set_app_steam_launch_mode_configured(const std::string &uuid, const std::string &mode);
    bool session_shutdown_requested() const;
    session_status_view_t get_session_status_view(const std::string &unique_id, bool can_launch);
    session_stop_snapshot_t get_session_stop_snapshot(const std::string &unique_id, bool can_launch);
    /// A claimed stop. The owning caller must drain it before moving or destroying this proc_t.
    /// Dropping an unqueued ticket releases admission without tearing down the session.
    class session_shutdown_ticket_t {
    public:
      ~session_shutdown_ticket_t();
      session_shutdown_ticket_t(const session_shutdown_ticket_t &) = delete;
      session_shutdown_ticket_t &operator=(const session_shutdown_ticket_t &) = delete;
      session_stop_result_t complete(); // exactly once; retains the original cleanup budgets
      bool publish_native_end() noexcept;
    private:
      friend class proc_t;
      struct state_t;
      explicit session_shutdown_ticket_t(std::unique_ptr<state_t> state);
      std::unique_ptr<state_t> _state;
    };
    struct session_shutdown_admission_t {
      session_stop_result_t result;
      std::unique_ptr<session_shutdown_ticket_t> ticket;
    };
    session_shutdown_admission_t prepare_session_shutdown(
      const std::string &unique_id, std::string_view expected_token,
      bool can_launch, bool require_exact_token);
    bool native_end_pending() const;
    session_snapshot_guard_t try_session_status_guard();
    session_stop_result_t request_session_shutdown(
      const std::string &unique_id,
      std::string_view expected_token,
      bool can_launch,
      bool require_exact_token
    );
    boost::process::v1::environment get_env();
    void resume();
    /**
     * @param expected_ending_session_generation The media session generation whose end led here,
     *        as stream::join knows it; 0 when the caller names none. Only the private trace reads it.
     */
    void pause(std::uint64_t expected_ending_session_generation = 0);
    void terminate(bool immediate = false, bool needs_refresh = true);
    /**
     * @brief terminate() for someone ending the session on purpose: the console's Close App and
     *        Disconnect, and Browser Stream's Stop.
     *
     * The difference is Game Mode: there the title the stream opened is asked to close as well,
     * which no other stop does.
     */
    void end_session(bool immediate = false, bool needs_refresh = true);
    /// Console Close App: retire this launch's exact host media only after owning stop admission.
    void end_session_and_retire_owned_media();
    bool terminate_if(const std::function<bool()> &condition,
                      const std::function<void()> &before_terminate);
    bool terminate_abandoned_desktop_takeover(std::string_view session_token);
    void terminate_from_admitted_launch();
    bool reload_configuration_from_file(const std::string &file_name);
    void reload_configuration(proc_t &&parsed);
#if defined(POLARIS_TESTS) && defined(__linux__)
    bool isolated_session_capture_failure_retains_generation_for_tests(
      std::string_view session_instance_id,
      pid_t forced_capture_failure_pid
    );
    bool non_cage_detached_generation_cleanup_for_tests(
      std::string_view session_instance_id,
      pid_t direct_child_pid
    );
    bool non_cage_detached_capture_failure_retains_generation_for_tests(
      std::string_view session_instance_id,
      pid_t forced_capture_failure_pid
    );
    host_virtual_shutdown_test_result_t host_virtual_shutdown_for_tests(
      std::string_view session_instance_id,
      pid_t child_pid,
      bool force_capture_failure,
      bool retry,
      bool wrong_owner,
      bool fail_first_destroy
    );

    bool non_cage_detached_partial_launch_cleanup_for_tests(
      std::string_view session_instance_id,
      pid_t prior_child_pid
    );
    bool terminate_session_owned_steam_before_cage_stop_for_tests(
      const ctx_t &app,
      bool session_owned_cage,
      std::string_view session_instance_id
    );
#endif
#if defined(POLARIS_TESTS)
    void set_active_launch_for_tests(
      const ctx_t &app,
      std::shared_ptr<rtsp_stream::launch_session_t> launch_session
    );
    std::pair<const void *, const void *> session_lifecycle_identity_for_tests() const;
    const void *capture_preparation_owner_for_tests() const;
    void with_session_lifecycle_lock_for_tests(const std::function<void()> &callback);
#ifdef __linux__
    void set_session_inhibitor_for_tests(std::unique_ptr<session_manager::lock_inhibitor_t> inhibitor);
    void set_epic_setup_metadata_for_tests(
      std::function<epic_library::snapshot_t(const std::vector<std::filesystem::path> &)> reader,
      std::function<void()> observer);
#endif
    bool begin_session_stop_for_tests();
    void finish_session_stop_for_tests(bool committed);
    /**
     * @brief Makes `app` the running app, as a launch whose command detached leaves it, without
     *        starting anything. clear_running_app_for_tests() leaves the host with no app again.
     */
    void set_running_app_for_tests(const ctx_t &app);
    /// Hand the app a private controller, as execute() does before a launch's commands run.
    void set_retained_gamepad_for_tests(std::shared_ptr<input::retained_gamepad_t> retained);
    /// Adopt a real, already-exited child for running() cleanup tests; never spawns a process.
    void set_exited_app_child_for_tests(boost::process::v1::child child);
    /// When the app's program was launched, for running() to tell how soon after launch it ended.
    void set_app_launch_time_for_tests(std::chrono::steady_clock::time_point launched);
    void clear_running_app_for_tests();
    /// Stop admission is held; the observer runs without the metadata mutex, before media claim.
    void set_stop_before_media_observer_for_tests(std::function<void()> observer);
    /// Observe real shutdown before/after terminate_impl; the before callback may hold a test barrier.
    void set_session_shutdown_observer_for_tests(std::function<void(bool)> observer);
#endif

  private:
    struct session_lifecycle_sync_t {
      std::recursive_mutex mutex;
      std::atomic<std::shared_ptr<const char>> capture_owner {std::make_shared<const char>()};
      // Protected by mutex; binds the launch metadata to its admission identity.
      std::shared_ptr<const char> metadata_capture_owner {capture_owner.load()};
      std::weak_ptr<rtsp_stream::launch_session_t> capture_launch;
#ifdef __linux__
      // Mutex-protected scoped Console stop owner; only that stop may clean up during its drain.
      const void *console_cleanup_owner = nullptr;
      // Coalesces all owner setup reads, including two tabs selecting different titles.
      std::atomic<bool> epic_setup_reading {false};
#endif
      /// Set while a stop runs because someone ended the session on purpose.
      std::atomic<bool> stop_ends_session {false};
      // Exact accepted native-End ticket identity; not a cleanup-completion flag.
      std::atomic<const void *> native_end_ticket {nullptr};
    };

    epic_library::snapshot_t epic_setup_metadata(const std::vector<std::filesystem::path> &homes);
#if defined(POLARIS_TESTS) && defined(__linux__)
    std::function<epic_library::snapshot_t(const std::vector<std::filesystem::path> &)> _epic_setup_metadata_reader;
#endif

    void launch_input_only_impl(std::shared_ptr<rtsp_stream::launch_session_t> launch_session);
    int execute_impl(
      const ctx_t& app,
      std::shared_ptr<rtsp_stream::launch_session_t> launch_session,
      bool no_active_sessions_at_launch
    );
    void terminate_impl(bool immediate, bool needs_refresh,
                        const std::function<bool(const rtsp_stream::launch_session_t &)> &prepared_matches = {});
    /// terminate() and end_session(): take the lifecycle gate, then tear down.
    void stop(bool immediate, bool needs_refresh, bool ends_session, bool retire_owned_media = false);
#ifdef __linux__
    bool request_session_owned_steam_graceful_shutdown_before_cage_stop();
    /// Ask the private session app rooted at app_root_pid to close its windows; returns how many were asked.
    int request_private_steam_app_window_close(pid_t app_root_pid) const;
    /// Stop a private labwc session's apps in order, the game and then its launcher, while the
    /// compositor is still up. It never stops the compositor; the generation cleanup after it does.
    void stop_private_session_apps_before_compositor(bool immediate);
    bool terminate_session_owned_steam_before_cage_stop();
    bool cleanup_tracked_detached_children_after_launch_failure();
    bool retry_retained_steam_shutdown();
    void finalize_isolated_session_runtime(bool runtime_was_stopped_externally);
    void terminate_isolated_session_generation();
    void finish_isolated_session_generation_cleanup();
    std::shared_ptr<const steam_big_picture_guard_snapshot_t> snapshot_steam_big_picture_input_guard(
      bool use_cage_compositor,
      bool mirror_desktop,
      bool nested_wsi_session
    ) const;
    void start_steam_big_picture_input_guard(
      const boost::process::v1::environment &launch_env,
      std::shared_ptr<const steam_big_picture_guard_snapshot_t> snapshot
    );
    void stop_steam_big_picture_input_guard();
#endif
    session_lifecycle_sync_t &session_lifecycle_sync() const;
    session_stop_result_t complete_session_shutdown(session_shutdown_ticket_t &ticket);
    session_stop_snapshot_t get_session_stop_snapshot_locked(
      const std::string &unique_id,
      bool can_launch,
      std::string_view expected_token,
      bool require_exact_token,
      const rtsp_stream::session_snapshot_t &rtsp_snapshot,
      bool stop_in_progress,
      bool refresh_running = true
    );

#ifdef POLARIS_TESTS
    std::function<void(bool)> _session_shutdown_observer_for_tests;
    std::function<void()> _stop_before_media_observer_for_tests;
#endif
    int _app_id = 0;
    std::string _app_name;

    boost::process::v1::environment _env;

    std::shared_ptr<rtsp_stream::launch_session_t> _launch_session;
    std::shared_ptr<config::input_t> _saved_input_config;
    audio::audio_ctx_ref_t _audio_context;

    std::vector<ctx_t> _apps;
    std::shared_ptr<const library_artwork_index_t> _library_artwork_index;
    ctx_t _app;
    std::chrono::steady_clock::time_point _app_launch_time;
    /// Why the host is ending the session, for the stopping event, when its app's program ended soon after launch.
    std::string _host_end_reason;

    // If no command associated with _app_id, yet it's still running
    bool placebo {};

    boost::process::v1::child _process;
    boost::process::v1::group _process_group;

    file_t _pipe;
    std::unordered_set<std::string> _session_env_keys;
#ifdef __linux__
    std::shared_ptr<steam_big_picture_guard_runtime_t> _steam_big_picture_guard;
    std::unique_ptr<session_manager::lock_inhibitor_t> _session_inhibitor;
    std::string _session_instance_id;
    std::optional<epic_library::installation_t> _epic_title;
    std::unique_ptr<platf::epic::adopted_game_t> _epic_grant;
    std::string _epic_grant_revision;
    std::optional<platf::epic::launcher_proof_t> _epic_launcher_proof;
    platf::epic::setup_history_t _epic_setup;
    std::string _epic_setup_epoch;
    std::optional<platf::epic::private_session_t> _epic_private_session;
    std::uint64_t _epic_private_request_ticks = 0;
    std::uint64_t _epic_private_birth_upper_ticks = 0;
    bool _epic_private_requested = false;
    bool _epic_private_grant_retired = false;
    std::optional<std::filesystem::path> _epic_private_held_image;
    platf::epic::observation_t retain_epic_private_game(); // Caller holds the lifecycle mutex.
    std::vector<pidfd_handle_t> _detached_child_pidfds;
    bool _detached_child_authority_complete = true;
    bool _session_used_cage_compositor = false;
    bool _session_used_gamescope_runtime = false;
    bool _exact_generation_cleanup_complete = true;
    // An End request still owns the app/output until its exact generation can
    // be drained. Kept separately from process liveness and launch authority.
    bool _host_virtual_cleanup_pending = false;
    /// This teardown's private app phase ran before the compositor stopped, so the sweep after it
    /// is a check. Read and cleared by the generation cleanup.
    bool _private_apps_stopped_before_compositor = false;
    std::optional<retained_steam_shutdown_t> _retained_steam_shutdown;
    /// The Steam title this launch opened in the Steam that runs Game Mode. Empty when there is none,
    /// or when the title was open before the launch and so is not this session's to close.
    std::string _game_mode_launched_appid;
    /// Whether this session started with the host in Game Mode, so its Steam cleanup is not its own.
    bool _session_started_in_game_mode = false;
    /// #204: the committed transition this session's end may restore; 0 for none.
    std::uint64_t _prelaunch_transition_generation = 0;
    bool _keep_desktop_steam = false;
    bool _desktop_steam_preexisting = false;
    std::string _desktop_launched_appid;
    std::optional<platf::steam_title::process_t> _desktop_title_root;
    std::chrono::steady_clock::time_point _desktop_title_claim_deadline {};
    void capture_desktop_title();
    bool close_desktop_title();
#endif
    std::vector<cmd_t>::const_iterator _app_prep_it;
    std::vector<cmd_t>::const_iterator _app_prep_begin;
    std::shared_ptr<session_lifecycle_gate_t> _session_lifecycle_gate {std::make_shared<session_lifecycle_gate_t>()};
    std::shared_ptr<input::retained_gamepad_t> _retained_gamepad;
    std::shared_ptr<session_lifecycle_sync_t> _session_lifecycle_sync {std::make_shared<session_lifecycle_sync_t>()};
    std::uint64_t _session_generation = 0;
    bool _client_session_report_recorded = false;
    std::chrono::steady_clock::time_point _client_session_report_recorded_at {};
    std::string _client_session_report_recorded_unique_id;
  };

  boost::filesystem::path
  find_working_directory(const std::string &cmd, const boost::process::v1::environment &env);

  /// How soon after its launch an app's program can end and still be named as the reason the session ends.
  inline constexpr std::chrono::seconds k_early_exit_window {10};

  /**
   * @brief Say how an app's program ended soon after its launch, for the log and the stopping event.
   * @param wait_status What waiting for the program returned: a POSIX wait status, or the exit code on Windows.
   * @param after_launch How long after the launch it ended.
   * @return A clause such as "the app's program exited 0.2 s after it started, with code 127, ...".
   */
  std::string early_exit_reason(int wait_status, std::chrono::milliseconds after_launch);

  /// A path an app entry names that is not on disk, found before its launch starts anything.
  struct missing_launch_path_t {
    bool working_folder = false;  ///< the entry's working folder, rather than its program
    std::string path;
  };

  /**
   * @brief Find the program or the working folder an app entry names when it is missing on disk.
   * @details Checks only what the entry names outright: the program its command starts, when the
   *          command gives it as an absolute path (after a leading `env` and its NAME=value words),
   *          and the working folder, when one is set. A program looked up on PATH, a URL, an `env`
   *          with options or a command that cannot be split is left to the launch, as before.
   * @param exists Whether a path is on disk; true when that cannot be told.
   * @return The program when it is missing, else the working folder when that is, else empty.
   */
  std::optional<missing_launch_path_t> missing_launch_path(
    const std::string &cmd,
    const std::string &working_dir,
    const std::function<bool(const std::string &)> &exists
  );

  void refresh(const std::string &file_name, bool needs_terminate = true);
  void migrate_apps(nlohmann::json* fileTree_p, nlohmann::json* inputTree_p);
  std::optional<proc::proc_t> parse(const std::string &file_name);

  /**
   * @brief Initialize proc functions
   * @return Unique pointer to `deinit_t` to manage cleanup
   */
  std::unique_ptr<platf::deinit_t> init();

  /**
   * @brief Terminates all child processes in a process group.
   * @param proc The child process itself.
   * @param group The group of all children in the process tree.
   * @param exit_timeout The timeout to wait for the process group to gracefully exit.
   */
  void terminate_process_group(boost::process::v1::child &proc, boost::process::v1::group &group, std::chrono::seconds exit_timeout);

  extern proc_t proc;

  extern int input_only_app_id;
  extern std::string input_only_app_id_str;
  extern int terminate_app_id;
  extern std::string terminate_app_id_str;
}  // namespace proc

#ifdef BOOST_PROCESS_VERSION
  #undef BOOST_PROCESS_VERSION
#endif
