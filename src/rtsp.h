/**
 * @file src/rtsp.h
 * @brief Declarations for RTSP streaming.
 */
#pragma once

// standard includes
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <list>
#include <vector>

// local includes
#include "crypto.h"
#include "launch_failure.h"
#include "pyrowave_availability.h"
#include "session_input_capabilities.h"
#include "stream_bitrate.h"
#include "thread_safe.h"
#include "vrr_session_policy.h"
#include "vrr_trace.h"

#ifdef _WIN32
  #include <windows.h>
#endif

// Resolve circular dependencies
namespace stream {
  struct session_t;
  struct config_t;
}

namespace rtsp_stream {
  constexpr auto RTSP_SETUP_PORT = 21;

  enum class session_role_e {
    none,
    viewer,
    controller,
  };

  struct session_snapshot_t {
    int active_sessions = 0;
    int pending_sessions = 0;
    int viewer_count = 0;
    session_role_e requester_role = session_role_e::none;
    std::vector<std::string> requester_session_tokens;
  };

  struct launch_session_t {
    uint32_t id;

    crypto::aes_t gcm_key;
    crypto::aes_t iv;

    std::string av_ping_payload;
    uint32_t control_connect_data;

    // The saved game admitted for this host stream. Empty for other session types.
    std::string history_game_uuid;
    std::string device_name;
    std::string unique_id;
    /**
     * @brief The paired device's client_family as it launched: "nova" once it has called the
     *        Polaris API, which only Nova does, and empty for every other client.
     *
     * Copied here so the stream reads it without the pairing lock, which nvhttp holds while it asks
     * RTSP for its sessions, the opposite order to a stream starting under RTSP's session lock.
     */
    std::string client_family;
    /**
     * @brief The size of display to create for this device, as WIDTHxHEIGHTxFPS; empty for the
     *        stream size, which is what every release before this one used.
     */
    std::string virtual_display_mode;
    /**
     * @brief How many pixels that created screen puts in a point; 0 means the host decides.
     *
     * A desktop is read at arm's length rather than watched, so a screen made at the pixel count of
     * a ten inch panel is unusable at scale 1. Only the device knows how big its glass is.
     */
    double virtual_display_scale = 0.0;
    /**
     * @brief Whether this client named a topology for this launch and the host accepted it.
     *
     * Not the same as stream_mode being set: a paired always-virtual preference is normalised into
     * stream_mode for clients that did not lock their display mode, and that is a host-side default
     * rather than a choice. Only a client that asked can move an app off its desktop-mirror
     * semantics, so a stock Moonlight keeps the behaviour it has always had.
     */
    bool client_selected_topology = false;
    /// Controller type this client declared last time it streamed, so the pad created
    /// before the app starts can match. Zero when nothing has been observed yet.
    int controller_type = 0;
    /// Whether this client has reported an HDR10-capable display of its own.
    bool client_reports_hdr10_display = false;
    /// clientVrrRequested as this authenticated request carried it, and which request carried it. An
    /// input only: the stream freezes it per generation and reports its effective policy separately.
    vrr_policy::requested_e vrr_requested = vrr_policy::requested_e::absent;
    vrr_policy::admission_e vrr_admission = vrr_policy::admission_e::launch;
    // Explicit deterministic launch preset. This is never populated from
    // Doctor history or AI output.
    std::string profile_preference = "auto";
    // Nova may submit the already-resolved deterministic profile on the
    // authenticated /launch request. These values are then explicit launch
    // locks, avoiding dependence on a prior paired-settings persistence call.
    bool resolved_profile_from_client = false;
    std::optional<int> explicit_target_bitrate_kbps;
    // Hard capabilities captured after authenticated topology/client-profile
    // selection and re-applied by the final deterministic resolver.
    std::optional<int> host_max_fps;
    std::optional<bool> host_hdr_capable;
    std::string session_token;
    // The exact valid frameSubmissionLaunchNonce of this launch/resume attempt (#611), or empty. An
    // optional observational association only; it never changes launch semantics or grants authority.
    std::string frame_submission_launch_nonce;
    // This launch received the host offer; an unsolicited ANNOUNCE echo cannot negotiate it.
    std::atomic_bool packet_reception_feedback_offered {false};
    session_input_capabilities_t input_capabilities;
    // Set by the profile service after checking this paired device's access.
    std::string worker_profile_key;
    // Validated against this Space library before controller admission.
    std::string worker_library_target;
    std::string worker_library_name;
    // Lifecycle generation admitted by authenticated /launch or /resume.
    // RTSP SETUP must claim this exact generation before starting media.
    std::optional<std::uint64_t> lifecycle_generation;
    crypto::PERM perm;
    bool watch_only;
    bool temporary_authorization = false;
    // Shared with an allocated stream until it adopts prepared capture. Use
    // atomic shared_ptr operations because cancellation can race SETUP.
    std::atomic<std::shared_ptr<void>> capture_preparation;

    enum class setup_state_e : std::uint8_t {
      pending,
      handoff,
      started,
      cancelled,
    };

    bool try_begin_setup_handoff() {
      auto expected = setup_state_e::pending;
      return setup_state.compare_exchange_strong(expected, setup_state_e::handoff);
    }

    bool commit_setup_start() {
      auto expected = setup_state_e::handoff;
      return setup_state.compare_exchange_strong(expected, setup_state_e::started);
    }

    bool cancel_for_timeout() {
      auto expected = setup_state.load();
      while (expected == setup_state_e::pending || expected == setup_state_e::handoff) {
        if (setup_state.compare_exchange_weak(expected, setup_state_e::cancelled)) {
          capture_preparation.store({});
          return true;
        }
      }
      return false;
    }

    void cancel() {
      setup_state.store(setup_state_e::cancelled);
      capture_preparation.store({});
    }

    bool is_pending() const {
      return setup_state.load() == setup_state_e::pending;
    }

    bool is_pending_or_handoff() const {
      const auto state = setup_state.load();
      return state == setup_state_e::pending || state == setup_state_e::handoff;
    }

    bool is_cancelled() const {
      return setup_state.load() == setup_state_e::cancelled;
    }

    /** Sticky across selection cancellation and every allocation of this launch. */
    void require_worker_connection() { worker_connection_required_->store(true); }
    std::shared_ptr<const std::atomic_bool> worker_connection_requirement() const {
      return worker_connection_required_;
    }

    // Moonlight sends SETUP and PLAY over separate TCP connections, so started sessions remain admissible.
    bool accepts_control_connection() const {
      return setup_state.load() != setup_state_e::cancelled;
    }

    bool input_only;
    bool host_audio;
    int requested_width;
    int requested_height;
    int requested_fps;
    int width;
    int height;
    int fps;
    int gcmap;
    int surround_info;
    std::string surround_params;
    bool enable_hdr;
    bool enable_sops;
    bool virtual_display;
    bool mirror_desktop = false;
    bool force_private_after_desktop_steam_shutdown = false;
    // Session-scoped stream mode override from the /launch streamMode arg.
    // Empty = host default. Validated in make_launch_session; applied to the
    // in-memory config by proc_t::execute and restored at teardown.
    std::string stream_mode;
    // What the client explicitly named, before paired or unlocked defaults.
    // Empty names nothing and cannot conflict with a fixed app launch mode.
    std::string client_named_selection;
    // Assertion copied from deterministic /optimize topology_resolution.resolved.
    // It never selects topology; final process resolution must equal it or the
    // exact launch/resume fails closed.
    std::string expected_stream_mode;
    // Session-scoped encoder selection from /launch. "auto" explicitly asks
    // Polaris to apply its automatic policy for this launch; empty preserves
    // the host default for legacy clients.
    std::string encoder_backend;
    bool encoder_backend_explicit = false;
    // Assertion copied from /optimize. It describes the requested selection
    // mode (including "auto"), while effective_encoder_backend records the
    // concrete backend that passed the launch-time probe.
    std::string expected_encoder_backend;
    std::string effective_encoder_backend;
    bool user_locked_display_mode = false;
    bool user_locked_virtual_display = false;
    uint32_t scale_factor;
    std::optional<int> paired_target_bitrate_kbps;
    std::optional<int> target_bitrate_kbps;
    // What decided target_bitrate_kbps, such as stability_preset_selected or paired_bitrate_setting.
    std::string target_bitrate_source;
    std::optional<int> nvenc_tune;
    std::optional<std::string> preferred_codec;
    // The codec the client said at /launch or /resume it will ask for at ANNOUNCE, lower case, or
    // empty when it did not say. It selects nothing: the handshake still picks the codec. It only
    // lets a refusal that depends on the codec happen where its reason reaches the client.
    std::string requested_video_codec;
    // Set by the selected producer, then inherited by clients joining this app.
    pyrowave_availability::sdr_source_e pyrowave_sdr_source = pyrowave_availability::sdr_source_e::none;

    int refuse_declared_pyrowave_hdr(bool requested_hdr) const;
    std::string optimization_source;
    std::string optimization_reasoning;
    std::string optimization_confidence;
    std::string optimization_cache_status;
    std::string optimization_normalization_reason;
    int optimization_recommendation_version = 0;
    std::string pacing_policy;
    // How the display mode was chosen, for the Doctor. Only recorded once the stream starts:
    // a launch can still be refused after the decision (another client's session, a watch
    // request that does not match), and a refused launch must not describe a running stream.
    std::string display_mode_requested;
    std::string display_mode_applied;
    bool display_mode_pinned_by_host = false;

    std::atomic<setup_state_e> setup_state {setup_state_e::pending};
    std::optional<crypto::cipher::gcm_t> rtsp_cipher;
    std::string rtsp_url_scheme;
    uint32_t rtsp_iv_counter;

    std::list<crypto::command_entry_t> client_do_cmds;
    std::list<crypto::command_entry_t> client_undo_cmds;

  #ifdef _WIN32
    GUID display_guid{};
  #endif

    // Passive launch field provenance; no pointers to resolution JSON or the optimization layer list.
    vrr_trace::session_policy_t trace_display_policy;

  private:
    const std::shared_ptr<std::atomic_bool> worker_connection_required_ =
      std::make_shared<std::atomic_bool>(false);
  };

  bool launch_session_raise(std::shared_ptr<launch_session_t> launch_session);
  void cancel_pending_launch_for_client(std::string_view unique_id, std::string_view token = {});
  std::shared_ptr<launch_session_t> take_pending_launch_for_client(std::string_view unique_id, std::string_view token = {});
  void finish_cancelled_launch(const std::shared_ptr<launch_session_t> &launch);

  /**
   * @brief Clear state for the specified launch session.
   * @param launch_session_id The ID of the session to clear.
   */
  void launch_session_clear(uint32_t launch_session_id);

  /**
   * Finish one exact authenticated launch after abort or selected-stream
   * teardown. Unlike launch_session_clear(), this atomically cancels any
   * matching pending RTSP state and retires its multiseat selection.
   */
  void launch_session_finish(
    uint32_t launch_session_id,
    std::uint64_t lifecycle_generation
  );

  /**
   * @brief Get the number of active sessions.
   * @return Count of active sessions.
   */
  int session_count();
  int viewer_count();

  std::shared_ptr<stream::session_t>
  find_session(const std::string_view& uuid);

  session_snapshot_t session_snapshot(const std::string_view& uuid);

  /** The ceiling a client's bitrate request meets at the handshake, and what it set aside. */
  struct session_bitrate_ceiling_t {
    /// 0 when nothing caps the request.
    int ceiling_kbps = 0;
    std::string source;
    /// A launch target lower than the request that the codec does not apply. PyroWave only.
    int set_aside_kbps = 0;
    std::string set_aside_source;
  };

  /**
   * @brief The ceiling for a client's bitrate request.
   *
   * Every codec but PyroWave is capped by the bitrate its launch resolved, or by max_bitrate when the
   * launch resolved none. A launch resolves its bitrate before it knows the codec, from a preset, a
   * device profile or a saved paired profile sized for H.264, so a PyroWave stream keeps its client's
   * own request and only max_bitrate, the host's explicit cap, bounds it. A lower launch target is
   * reported as set aside, so the log and session status can name it.
   */
  session_bitrate_ceiling_t session_bitrate_ceiling(
    std::int64_t requested_kbps,
    bool pyrowave,
    std::optional<int> launch_target_kbps,
    const std::string &launch_target_source,
    int max_bitrate_kbps
  );

  /**
   * @brief Bound a client's bitrate request the way the handshake does, and record what that did to it.
   *
   * The warp factor multiplies the request, then the ceiling cuts what that gives. request records the
   * client's own total, the warp factor, the cap when it cut the request, and a launch cap PyroWave set
   * aside, so session status can say what stood between the client's request and the total it split.
   * @param client_kbps What the client asked for.
   * @param warp_factor How many times limit_framerate renders faster than the client streams; 0 or 1
   *   when it does not.
   * @return The total the handshake splits.
   */
  std::int64_t bound_session_request(
    stream_bitrate::request_t &request,
    std::int64_t client_kbps,
    std::size_t warp_factor,
    const session_bitrate_ceiling_t &ceiling
  );

  /**
   * @brief The refusal for a stream that would share the host's one capture with another codec's,
   *        or nothing when it can share it.
   * @param incoming_pyrowave Whether the stream asking to start is PyroWave.
   * @details Counts every stream in the server that captures on this host, stopping ones included,
   *          because a stopping stream can still hold the capture for a moment. See
   *          pyrowave_availability::shares_capture.
   */
  std::optional<launch_failure::record_t> capture_in_use_refusal(bool incoming_pyrowave);

  /** Advertise the input features implemented by this launch's consumer. */
  std::uint32_t session_feature_flags(const launch_session_t &launch, std::uint32_t host_flags);

#ifdef POLARIS_TESTS
  std::optional<std::string> watch_profile_mismatch_for_tests(const launch_session_t &session, const stream::config_t &config);
  bool worker_media_matches_launch_for_tests(const launch_session_t &launch, const stream::config_t &config);
  std::optional<std::string> worker_media_mismatch_for_tests(const launch_session_t &launch, const stream::config_t &config);
  std::int64_t bound_session_bitrate_for_tests(
    std::int64_t requested_bitrate_kbps,
    std::size_t warp_factor,
    int session_bitrate_ceiling_kbps
  );
  session_role_e merge_session_role_for_tests(session_role_e current, bool watch_only);
  void accumulate_session_snapshot_for_tests(
    session_snapshot_t &snapshot,
    bool requester_matches,
    bool watch_only
  );
  std::uint64_t launch_timer_generation_for_tests();
  bool expire_pending_launch_for_tests(uint32_t launch_session_id, std::uint64_t timer_generation);
  bool control_command_admissible_for_tests(const launch_session_t &launch_session);
  bool dispatch_control_command_for_tests(
    launch_session_t &launch_session,
    std::function<void()> on_dispatch,
    std::function<void()> on_reject
  );
  void reset_cleanup_call_count_for_tests();
  unsigned cleanup_call_count_for_tests();
  void set_cleanup_unlocked_probe_for_tests(std::function<void()> probe);
  void set_cleanup_session_probe_for_tests(std::function<void()> probe);
  void run_cleanup_for_tests();
  enum class setup_insert_result_e {
    started,
    cancelled,
    failed,
  };
  setup_insert_result_e run_setup_insert_for_tests(
    launch_session_t &launch_session,
    bool cancel_after_insert,
    int start_result
  );
  void add_session_for_tests(launch_session_t &launch_session, bool stopping);
  /// Run the session through the real RTSP handlers over loopback.
  int announce_for_tests(launch_session_t &session, const std::string &sdp, std::string *reason = nullptr);
  std::string describe_for_tests(launch_session_t &session);
  /// The same, streaming the given video format.
  void add_session_for_tests(launch_session_t &launch_session, bool stopping, int video_format);
#endif

  std::list<std::string>
  get_all_session_uuids();

  /**
   * @brief Terminates all running streaming sessions.
   */
  void terminate_sessions();

  /// Caller owns the host stop admission. Retire only ordinary host media and pending launch
  /// matching its nonempty owner/token and admitted lifecycle generation; leave all others alone.
  void terminate_owned_host_sessions(std::string_view unique_id, std::string_view token,
                                    std::uint64_t lifecycle_generation);

  /**
   * @brief Runs the RTSP server loop.
   */
  void start();
}  // namespace rtsp_stream
