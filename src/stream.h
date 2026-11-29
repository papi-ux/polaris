/**
 * @file src/stream.h
 * @brief Declarations for the streaming protocols.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "audio.h"
#include "crypto.h"
#include "stream_bitrate.h"
#include "video.h"

#ifdef __linux__
  #include "platform/linux/multiseat_worker_launch_connection.h"
namespace multiseat {
  struct seat_handle_t;

  namespace input {
    class authority_t;
    class moonlight_controller_feedback_hub_t;
    class moonlight_session_binding_registry_t;
  }  // namespace input
}  // namespace multiseat
#endif

namespace stream {
  constexpr auto VIDEO_STREAM_PORT = 9;
  constexpr auto CONTROL_PORT = 10;
  constexpr auto AUDIO_STREAM_PORT = 11;

  struct session_t;

  /**
   * Record one control-channel network report in stream telemetry.
   *
   * A report with a client address updates that client's mirror and the
   * top-level fields when it is the primary client. An address-less report
   * updates only the top-level fields. RTT feeds network risk; the ENet loss
   * EWMA remains diagnostic-only control-channel context.
   */
  void record_network_stats(const std::string &client_ip,
                            double latency_ms,
                            double control_packet_loss,
                            std::uint64_t bytes_sent);

  struct session_profile_t {
    std::string device_name;
    int width = 0;
    int height = 0;
    int bitrate_kbps = 0;
    int video_format = 0;
    int dynamic_range = 0;
    int requested_fps = 0;
    int session_target_fps = 0;
  };

  struct config_t {
    audio::config_t audio;
    video::config_t monitor;

    int packetsize;
    int minRequiredFecPackets;
    int mlFeatureFlags;
    int controlProtocolType;
    int audioQosType;
    int videoQosType;

    uint32_t encryptionFlagsEnabled;
    // Optional matched native reception observation; never an encryption-policy input.
    bool native_reception_enabled = false;

    std::optional<int> gcmap;

    /// What the client asked for at the handshake, and what the host did to it.
    stream_bitrate::request_t bitrate_request;
  };

  namespace session {
    enum class state_e : int {
      STOPPED,  ///< The session is stopped
      STOPPING,  ///< The session is stopping
      STARTING,  ///< The session is starting
      RUNNING,  ///< The session is running
    };

    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session);
    bool uses_host_process(const session_t &session);
    bool stops_when_host_exits(const session_t &session, bool host_running, bool peer_connected);
    session_profile_t profile(const session_t& session);
    std::string uuid(const session_t& session);
    std::string session_token(const session_t& session);
    std::uint32_t launch_session_id(const session_t& session);
    std::uint64_t launch_lifecycle_generation(const session_t& session);
    std::uint64_t generation(const session_t &session);
    bool uuid_match(const session_t& session, const std::string_view& uuid);
    bool is_watch_only(const session_t& session);
    /** @brief Whether the session may send controller input, and so holds pads of its own. */
    bool has_controllers(const session_t& session);
    bool update_device_info(session_t& session, const std::string& name, const crypto::PERM& newPerm);
#ifdef __linux__
    /** @brief Whether this Mirror Desktop connection can send keys to the host seat. */
    bool has_mirror_keyboard(const session_t &session);
    enum class multiseat_input_bind_status_e {
      bound,
      invalid_session_state,
      already_bound,
      open_failed,
      worker_connection_rejected,
    };

    /**
     * Explicitly replace singleton input for a not-yet-started authenticated
     * session with one already-admitted multiseat seat. The default-off
     * activation gate is the only production caller.
     */
    multiseat_input_bind_status_e bind_multiseat_input(
      session_t &session,
      multiseat::input::authority_t &authority,
      multiseat::input::moonlight_session_binding_registry_t &binding_registry,
      multiseat::seat_handle_t handle,
      std::shared_ptr<
        multiseat::input::moonlight_controller_feedback_hub_t
      > feedback_hub,
      bool controller_feedback,
      multiseat::input::worker_connection_selection_t worker_connection = {}
    );
    bool multiseat_input_bound(const session_t &session);
    bool multiseat_input_bound_to(const session_t &session, std::uint64_t generation);
#endif
    int start(session_t &session, const std::string &addr_string);
    void stop(session_t &session);
    void graceful_stop(session_t& session);
    void join(session_t &session);
    void cancel_disconnect_resume_timeout();
    state_e state(session_t &session);
#ifdef POLARIS_TESTS
    /** Observe and abort before any singleton host transport/capture starts. */
    void set_host_start_abort_hook_for_tests(std::function<void()> hook);
    unsigned exchange_active_count_for_tests(unsigned count);
    unsigned exchange_active_host_count_for_tests(unsigned count);
    void set_state_for_tests(session_t &session, state_e state);
    /** Wait for this session's first video ping as its video thread does; a ping given here is already queued. */
    int await_first_ping_for_tests(session_t &session, std::optional<std::string> ping);
    /** What the control thread would send as it retires this session once it is stopping. */
    std::optional<std::uint32_t> control_termination_code_for_tests(session_t &session);
    safe::mail_t mail_for_tests(session_t &session);
    const video::config_t &frozen_video_config_for_tests(const session_t &session);
    bool control_ended_for_tests(session_t &session);
    std::chrono::steady_clock::time_point register_control_session_for_tests(session_t &session);
    stream_packets::destination_t packet_destination_for_tests(session_t &session);

    /** Whether the session has claimed a connected control peer. */
    bool control_connected_for_tests(const session_t &session);

    /**
     * A control server on loopback, driven turn by turn the way the control thread drives it, so
     * real ENet clients can read what the host sends as a stream ends.
     */
    class control_wire_for_tests_t {
    public:
      control_wire_for_tests_t();
      ~control_wire_for_tests_t();
      control_wire_for_tests_t(const control_wire_for_tests_t &) = delete;
      control_wire_for_tests_t &operator=(const control_wire_for_tests_t &) = delete;

      /** The loopback port the control server listens on, or 0 when it could not bind. */
      std::uint16_t port() const;
      /** Publishes a session for a loopback client without session ids, matched by its address. */
      void publish(session_t &session);
      /** Services the control server once, as the control thread does after each turn. */
      void service(std::chrono::milliseconds timeout);
      /** The control thread's turn for a published session; true once it was retired. */
      bool turn(session_t &session, bool host_running);
      /** Peers told their stream ended that have neither gone nor been dropped yet. */
      std::size_t retiring_peers() const;

    private:
      struct impl_t;
      std::unique_ptr<impl_t> impl;
    };
#ifdef __linux__
    std::shared_ptr<multiseat::input::worker_launch_connection_t>
    worker_connection_for_tests(const session_t &session);
    /** Exercise the bound bridge without entering the network control loop. */
    bool route_multiseat_input_for_tests(
      session_t &session,
      std::span<const std::uint8_t> packet
    );
#endif
#endif
    unsigned active_count();
    /** Active sessions that stream the host's own app, rather than a Space worker's. */
    unsigned active_host_count();
    inline bool send(session_t& session, const std::string_view &payload);
  }  // namespace session
}  // namespace stream
