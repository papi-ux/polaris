/**
 * @file src/stream.cpp
 * @brief Definitions for the streaming protocols.
 */

// standard includes
#include <fstream>
#include <future>
#include <atomic>
#include <mutex>
#include <queue>
#include <thread>

// lib includes
#include <boost/endian/arithmetic.hpp>
#include <openssl/err.h>
#include <rs.h>

extern "C" {
  // clang-format off
#include <moonlight-common-c/src/Limelight-internal.h>
  // clang-format on
}

// local includes
#include "play_history.h"
#include "adaptive_bitrate.h"
#include "config.h"
#include "control_messages.h"
#include "crypto.h"
#include "display_device.h"
#include "doctor_actions.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "nvhttp.h"
#include "platform/common.h"
#ifdef __linux__
  #include "platform/linux/multiseat_moonlight_activation.h"
  #include "platform/linux/multiseat_moonlight_live_session.h"
  #include "platform/linux/multiseat_worker_launch_connection.h"
  #include "platform/linux/multiseat_worker_media_pump.h"
  #include "platform/linux/session_media.h"
#endif
#include "process.h"
#include "pyrowave_advice.h"
#include "stream.h"
#include "stream_applied_pacing.h"
#include "stream_fec.h"
#include "stream_fec_status.h"
#include "stream_frame_feedback.h"
#include "stream_native_reception.h"
#include "stream_native_reception_trace.h"
#include "stream_pacing.h"
#include "stream_recorder.h"
#include "stream_start_outcome.h"
#include "stream_stats.h"
#include "vrr_rtp_timestamp.h"
#include "vrr_trace.h"
#include "video_packet_trace_fields.h"
#include "sync.h"
#include "system_tray.h"
#include "thread_safe.h"
#include "utility.h"
#include "confighttp.h"

#define IDX_START_A 0
#define IDX_START_B 1
#define IDX_INVALIDATE_REF_FRAMES 2
#define IDX_LOSS_STATS 3
#define IDX_INPUT_DATA 5
#define IDX_RUMBLE_DATA 6
#define IDX_TERMINATION 7
#define IDX_PERIODIC_PING 8
#define IDX_REQUEST_IDR_FRAME 9
#define IDX_ENCRYPTED 10
#define IDX_HDR_MODE 11
#define IDX_RUMBLE_TRIGGER_DATA 12
#define IDX_SET_MOTION_EVENT 13
#define IDX_SET_RGB_LED 14
#define IDX_EXEC_SERVER_CMD 15
#define IDX_SET_CLIPBOARD 16
#define IDX_FILE_TRANSFER_NONCE_REQUEST 17
#define IDX_SET_ADAPTIVE_TRIGGERS 18

static const short packetTypes[] = {
  0x0305,  // Start A
  0x0307,  // Start B
  0x0301,  // Invalidate reference frames
  0x0201,  // Loss Stats
  0x0204,  // Frame Stats (unused)
  0x0206,  // Input data
  0x010b,  // Rumble data
  0x0109,  // Termination
  0x0200,  // Periodic Ping
  0x0302,  // IDR frame
  0x0001,  // fully encrypted
  0x010e,  // HDR mode
  0x5500,  // Rumble triggers (Sunshine protocol extension)
  0x5501,  // Set motion event (Sunshine protocol extension)
  0x5502,  // Set RGB LED (Sunshine protocol extension)
  0x3000,  // Execute Server Command (Apollo protocol extension)
  0x3001,  // Set Clipboard (Apollo protocol extension)
  0x3002,  // File transfer nonce request (Apollo protocol extension)
  0x5503,  // Set Adaptive triggers (Sunshine protocol extension)
};

namespace asio = boost::asio;
namespace sys = boost::system;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace stream {
  static_assert(RS8_DATA_SHARDS_MAX == 255, "Frame FEC fitting assumes the RS8 wire envelope");
  namespace session {
    extern std::atomic_uint running_sessions;
    extern std::atomic_uint running_host_sessions;
    extern std::mutex stream_generation_boundary_mutex;
  }

  namespace {
    std::atomic_uint64_t disconnect_resume_timeout_generation {0};
  }

  namespace session {
    void cancel_disconnect_resume_timeout() {
      ++disconnect_resume_timeout_generation;
    }
  }  // namespace session

  namespace {
    void schedule_disconnect_resume_timeout(std::string app_name) {
      const auto timeout = config::stream.disconnect_resume_timeout;
      if (timeout.count() <= 0) {
        return;
      }

      const auto generation = ++disconnect_resume_timeout_generation;
      BOOST_LOG(info) << "Paused session for ["sv << app_name << "] will remain resumable for "sv
                      << timeout.count() << " second(s)"sv;

      std::thread([generation, timeout, app_name = std::move(app_name)] {
        std::this_thread::sleep_for(timeout);

        // Wait for any admitted launch to resolve without queueing a competing
        // stop. A successful launch cancels this generation before it releases
        // admission; a failed launch leaves the generation current so this
        // timeout can atomically claim the lifecycle stop.
        const auto timeout_is_current_and_idle = [generation]() {
          return disconnect_resume_timeout_generation.load(std::memory_order_relaxed) == generation &&
                 session::running_host_sessions.load(std::memory_order_relaxed) == 0;
        };
        const bool terminated = proc::proc.terminate_if(
          timeout_is_current_and_idle,
          [&app_name]() {
            BOOST_LOG(info) << "Paused session resume timeout expired for ["sv << app_name
                            << "]; terminating app"sv;
            confighttp::set_session_state(confighttp::session_state_e::tearing_down);
            confighttp::emit_session_event("stream_resume_timeout", "Paused session timed out");
          }
        );
        if (!terminated) {
          return;
        }
        confighttp::set_session_state(confighttp::session_state_e::idle);
        confighttp::emit_session_event("stream_ended", "Paused session timed out");
      }).detach();
    }
  }  // namespace

  enum class socket_e : int {
    video,  ///< Video
    audio  ///< Audio
  };

#pragma pack(push, 1)

  struct video_short_frame_header_t {
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint8_t headerType;  // Always 0x01 for short headers

    // Sunshine extension
    // Frame processing latency, in 1/10 ms units
    //     zero when the frame is repeated or there is no backend implementation
    boost::endian::little_uint16_at frame_processing_latency;

    // Currently known values:
    // 1 = Normal P-frame
    // 2 = IDR-frame
    // 4 = P-frame with intra-refresh blocks
    // 5 = P-frame after reference frame invalidation
    std::uint8_t frameType;

    // Length of the final packet payload for codecs that cannot handle
    // zero padding, such as AV1 (Sunshine extension).
    boost::endian::little_uint16_at lastPayloadLen;

    std::uint8_t unknown[2];
  };

  static_assert(
    sizeof(video_short_frame_header_t) == 8,
    "Short frame header must be 8 bytes"
  );

  struct video_packet_raw_t {
    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    RTP_PACKET rtp;
    char reserved[4];

    NV_VIDEO_PACKET packet;
  };

  struct video_packet_enc_prefix_t {
    std::uint8_t iv[12];  // 12-byte IV is ideal for AES-GCM
    std::uint32_t frameNumber;
    std::uint8_t tag[16];
  };

  struct audio_packet_t {
    RTP_PACKET rtp;
  };

  struct control_header_v2 {
    std::uint16_t type;
    std::uint16_t payloadLength;

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }
  };

  struct control_terminate_t {
    control_header_v2 header;

    std::uint32_t ec;
  };

  struct control_rumble_t {
    control_header_v2 header;

    std::uint32_t useless;

    std::uint16_t id;
    std::uint16_t lowfreq;
    std::uint16_t highfreq;
  };

  struct control_rumble_triggers_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint16_t left;
    std::uint16_t right;
  };

  struct control_set_motion_event_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint16_t reportrate;
    std::uint8_t type;
  };

  struct control_set_rgb_led_t {
    control_header_v2 header;

    std::uint16_t id;
    std::uint8_t r;
    std::uint8_t g;
    std::uint8_t b;
  };

  struct control_adaptive_triggers_t {
    control_header_v2 header;

    std::uint16_t id;
    /**
     * 0x04 - Right trigger
     * 0x08 - Left trigger
     */
    std::uint8_t event_flags;
    std::uint8_t type_left;
    std::uint8_t type_right;
    std::uint8_t left[DS_EFFECT_PAYLOAD_SIZE];
    std::uint8_t right[DS_EFFECT_PAYLOAD_SIZE];
  };

  struct control_hdr_mode_t {
    control_header_v2 header;

    std::uint8_t enabled;

    // Sunshine protocol extension
    SS_HDR_METADATA metadata;
  };

  typedef struct control_encrypted_t {
    std::uint16_t encryptedHeaderType;  // Always LE 0x0001
    std::uint16_t length;  // sizeof(seq) + 16 byte tag + secondary header and data

    // seq is accepted as an arbitrary value in Moonlight
    std::uint32_t seq;  // Monotonically increasing sequence number (used as IV for AES-GCM)

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    // encrypted control_header_v2 and payload data follow
  } *control_encrypted_p;

  // The length checks and first byte-level decode of each peer-supplied control message
  // live in control_messages.{h,cpp} so this thread and the opt-in fuzz target share one
  // owner. Pin the mirrored encrypted-header size the seam uses against the packed struct.
  static_assert(
    encrypted_control_header_size == sizeof(control_encrypted_t),
    "control_messages.h mirrors the packed encrypted control header size"
  );

  struct audio_fec_packet_t {
    RTP_PACKET rtp;
    AUDIO_FEC_HEADER fecHeader;
  };

#pragma pack(pop)

  constexpr std::size_t round_to_pkcs7_padded(std::size_t size) {
    return ((size + 15) / 16) * 16;
  }

  constexpr std::size_t MAX_AUDIO_PACKET_SIZE = 1400;

  using audio_aes_t = std::array<char, round_to_pkcs7_padded(MAX_AUDIO_PACKET_SIZE)>;

  using av_session_id_t = std::variant<asio::ip::address, std::string>;  // IP address or SS-Ping-Payload from RTSP handshake
  using message_queue_t = std::shared_ptr<safe::queue_t<std::pair<udp::endpoint, std::string>>>;
  using message_queue_queue_t = std::shared_ptr<safe::queue_t<std::tuple<socket_e, av_session_id_t, message_queue_t>>>;

  // return bytes written on success
  // return -1 on error
  static inline int encode_audio(bool encrypted, const audio::buffer_t &plaintext, uint8_t *destination, crypto::aes_t &iv, crypto::cipher::cbc_t &cbc) {
    // If encryption isn't enabled
    if (!encrypted) {
      std::copy(std::begin(plaintext), std::end(plaintext), destination);
      return plaintext.size();
    }

    return cbc.encrypt(std::string_view {(char *) std::begin(plaintext), plaintext.size()}, destination, &iv);
  }

  static inline void while_starting_do_nothing(std::atomic<session::state_e> &state) {
    while (state.load(std::memory_order_acquire) == session::state_e::STARTING) {
      std::this_thread::sleep_for(1ms);
    }
  }

  class control_server_t {
  public:
    int bind(net::af_e address_family, std::uint16_t port) {
      _host = net::host_create(address_family, _addr, port);

      return !(bool) _host;
    }

    // Get session associated with address.
    // If none are found, try to find a session not yet claimed. (It will be marked by a port of value 0
    // If none of those are found, return nullptr
    session_t *get_session(const net::peer_t peer, uint32_t connect_data);

    void register_session(session_t &session);

    // Circular dependency:
    //   iterate refers to session
    //   session refers to broadcast_ctx_t
    //   broadcast_ctx_t refers to control_server_t
    // Therefore, iterate is implemented further down the source file
    void iterate(std::chrono::milliseconds timeout);

    /**
     * @brief Call the handler for a given control stream message.
     * @param type The message type.
     * @param session The session the message was received on.
     * @param payload The payload of the message.
     * @param reinjected `true` if this message is being reprocessed after decryption.
     */
    void call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected);

    void map(uint16_t type, std::function<void(session_t *, const std::string_view &)> cb) {
      _map_type_cb.emplace(type, std::move(cb));
    }

    int send(const std::string_view &payload, net::peer_t peer) {
      auto packet = enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_RELIABLE);
      if (enet_peer_send(peer, 0, packet)) {
        enet_packet_destroy(packet);

        return -1;
      }

      return 0;
    }

    void flush() {
      enet_host_flush(_host.get());
    }

    /**
     * Closes the connection of a peer that was just sent a termination, without losing it.
     *
     * A disconnect sent in the same turn as the termination reaches a Moonlight client in the same
     * receive batch, and ENet's handling of that disconnect discards the termination the client has
     * received but not yet read. The client logged an unexpected disconnect (error -1) instead of the
     * host's graceful end, and Nova reconnected and relaunched the app the host had ended (#568).
     * The peer is disconnected once it has acknowledged everything sent to it, or dropped at the
     * deadline, so a client that stopped answering cannot keep it.
     */
    void retire_peer_after_termination(net::peer_t peer, std::chrono::steady_clock::time_point deadline) {
      enet_peer_disconnect_later(peer, 0);
      _retiring_peers.push_back({peer, deadline});
    }

    /**
     * Whether the event came from a retiring peer, which belongs to no session any more.
     *
     * Its traffic must never reach get_session(), which would let it claim a pending session.
     */
    bool consume_retiring_peer_event(ENetEvent &event) {
      const auto retiring = std::find_if(std::begin(_retiring_peers), std::end(_retiring_peers), [&event](const auto &candidate) {
        return candidate.peer == event.peer;
      });
      if (retiring == std::end(_retiring_peers)) {
        return false;
      }

      if (event.type == ENET_EVENT_TYPE_RECEIVE) {
        enet_packet_destroy(event.packet);
      } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
        // ENet has reset the peer and may hand it to the next connection.
        _retiring_peers.erase(retiring);
      }
      return true;
    }

    /// Drops every retiring peer whose deadline has passed.
    void expire_retiring_peers(std::chrono::steady_clock::time_point now) {
      std::erase_if(_retiring_peers, [now](const auto &retiring) {
        if (now < retiring.deadline) {
          return false;
        }
        enet_peer_disconnect_now(retiring.peer, 0);
        return true;
      });
    }

    /// Services retiring peers until each has gone or reached its deadline.
    void drain_retiring_peers() {
      while (!_retiring_peers.empty()) {
        expire_retiring_peers(std::chrono::steady_clock::now());
        if (_retiring_peers.empty()) {
          break;
        }
        iterate(5ms);
      }
    }

    bool has_retiring_peers() const {
      return !_retiring_peers.empty();
    }

    // Callbacks
    std::unordered_map<std::uint16_t, std::function<void(session_t *, const std::string_view &)>> _map_type_cb;

    // All active sessions (including those still waiting for a peer to connect)
    sync_util::sync_t<std::vector<session_t *>> _sessions;

    // ENet peer to session mapping for sessions with a peer connected
    sync_util::sync_t<std::map<net::peer_t, session_t *>> _peer_to_session;

    struct retiring_peer_t {
      net::peer_t peer;
      std::chrono::steady_clock::time_point deadline;
    };

    // Peers told their stream ended, until they disconnect or their deadline passes. Only the
    // control thread touches them, like every other ENet call.
    std::vector<retiring_peer_t> _retiring_peers;

    ENetAddress _addr;
    net::host_t _host;
  };

  struct broadcast_ctx_t {
    message_queue_queue_t message_queue_queue;

    std::thread recv_thread;
    std::thread video_thread;
    std::thread audio_thread;
    std::thread control_thread;

    asio::io_context io_context;

    udp::socket video_sock {io_context};
    udp::socket audio_sock {io_context};

    control_server_t control_server;
  };

#ifdef __linux__
  struct worker_connection_owner_t {
    explicit worker_connection_owner_t(
      std::shared_ptr<multiseat::input::worker_launch_connection_t> connection
    ): connection(std::move(connection)) {}
    ~worker_connection_owner_t() { connection->retire(); }
    const std::shared_ptr<multiseat::input::worker_launch_connection_t> connection;
  };
#endif

  struct session_t {
    config_t config;
    std::shared_ptr<void> capture_preparation;

    safe::mail_t mail;

    std::shared_ptr<input::input_t> input;

#ifdef __linux__
    // Immutable after start(). It is populated only by the explicit gated
    // bind_multiseat_input seam while this session is still stopped.
    std::shared_ptr<multiseat::input::moonlight_live_session_t>
      multiseat_input;
    mutable std::mutex multiseat_input_binding_mutex;
    bool multiseat_input_selection_closed = false;
    bool multiseat_launch_finished = false;
    std::unique_ptr<worker_connection_owner_t> worker_connection;
    // Never downgraded to host capture, including after reservation retirement.
    bool worker_connection_required = false;
    std::shared_ptr<const std::atomic_bool> launch_worker_connection_required;
#endif

#ifdef __linux__
    // Set once the audio socket knows its peer. The worker's media arrives on
    // one channel read by the video thread, which can reach an audio frame
    // before the audio thread has learned where to send it.
    std::atomic_bool audio_peer_known {false};
#endif

    std::thread audioThread;
    std::thread videoThread;

    std::chrono::steady_clock::time_point pingTimeout;

    // What the control stream did while this session waited for its first ping, on the steady
    // clock in nanoseconds, zero until it happens. A client that cannot build its decoder connects
    // and leaves before any ping, and that start has to read differently from a UDP path that never
    // delivered one.
    struct {
      std::atomic<std::int64_t> control_connected_ns {0};
      std::atomic<std::int64_t> control_disconnected_ns {0};
      std::atomic_bool pinged {false};
      std::atomic_bool timeout_reported {false};
    } start_watch;

    safe::shared_t<broadcast_ctx_t>::ptr_t broadcast_ref;

    boost::asio::ip::address localAddress;

    struct {
      std::string ping_payload;

      int lowseq;
      udp::endpoint peer;

      std::optional<crypto::cipher::gcm_t> cipher;
      std::uint64_t gcm_iv_counter;

      safe::mail_raw_t::event_t<bool> idr_events;
      safe::mail_raw_t::event_t<std::pair<int64_t, int64_t>> invalidate_ref_frames_events;

      std::unique_ptr<platf::deinit_t> qos;
    } video;

    struct {
      crypto::cipher::cbc_t cipher;
      std::string ping_payload;

      std::uint16_t sequenceNumber;
      // avRiKeyId == util::endian::big(First (sizeof(avRiKeyId)) bytes of launch_session->iv)
      std::uint32_t avRiKeyId;
      std::uint32_t timestamp;
      udp::endpoint peer;

      util::buffer_t<char> shards;
      util::buffer_t<uint8_t *> shards_p;

      audio_fec_packet_t fec_packet;
      std::unique_ptr<platf::deinit_t> qos;
    } audio;

    struct {
      crypto::cipher::gcm_t cipher;
      crypto::aes_t legacy_input_enc_iv;  // Only used when the client doesn't support full control stream encryption
      crypto::aes_t incoming_iv;
      crypto::aes_t outgoing_iv;

      std::uint32_t connect_data;  // Used for new clients with ML_FF_SESSION_ID_V1
      std::string expected_peer_address;  // Only used for legacy clients without ML_FF_SESSION_ID_V1

      net::peer_t peer;
      std::uint32_t seq;

      platf::feedback_queue_t feedback_queue;
      safe::mail_raw_t::event_t<video::hdr_info_t> hdr_queue;
    } control;

    std::uint32_t launch_session_id;
    // Exact generation admitted by /launch or /resume. Unlike the per-alloc
    // stream generation, this is known before RTSP constructs session_t and
    // can therefore fence a pending multiseat seat selection.
    std::uint64_t launch_lifecycle_generation = 0;
    std::string device_name;
    std::string device_uuid;
    std::string history_game_uuid;
    std::mutex history_mutex;
    std::atomic_bool history_started {false};
    bool media_retired = false;
#ifdef POLARIS_TESTS
    play_history::journal_t *history_fixture = nullptr;
#endif
    // The launching device's pairing-record client_family, "nova" or empty; see launch_session_t.
    std::string client_family;
    std::string session_token;

    // Process-lifetime-monotonic, assigned fresh in alloc() for every
    // session_t - unlike device_uuid, never repeats across a reconnect.
    // stream_stats uses this to reject a stale write/stop that arrives
    // after this uuid's slot has already been handed to a newer session.
    std::uint64_t session_generation = 0;

    // This generation's frame-submission sender ledger (#611), made in alloc() before any thread can
    // send for it and never replaced. Written only by videoBroadcastThread(), whatever the trace
    // setting; diagnostic, never a send, pacing, FEC or bitrate input. Null when it could not be made.
    std::shared_ptr<stream_frame_feedback::sender_ledger_t> frame_submission_ledger;
    std::shared_ptr<stream_native_reception::scope_t> native_reception;
    // Opaque private-trace id for that scope, set in alloc() only while POLARIS_VRR_TRACE_V2 is on; 0
    // otherwise. Never a bearer, session token or client identity, and never read outside the trace.
    std::uint64_t native_reception_trace_scope = 0;
    // The exact launch/resume attempt nonce this session was admitted with (#611), copied unchanged
    // from its launch session, or empty. Bound to this generation's timing scope only.
    std::string frame_submission_launch_nonce;

    // Accessed only by videoBroadcastThread(). Keeping one tracker per
    // session prevents multi-client summaries from being combined.
    fec_warning_tracker_t fec_warning_tracker;

    bool watch_only;
    bool mirror_desktop_keyboard;
    bool temporary_authorization = false;
    int requested_fps = 0;
    int session_target_fps = 0;
    std::string pacing_policy;
    std::string optimization_source;
    std::string optimization_confidence;
    std::string optimization_cache_status;
    std::string optimization_reasoning;
    std::string optimization_normalization_reason;
    int optimization_recommendation_version = 0;
    int paired_target_bitrate_kbps = 0;
    std::string display_mode_requested;
    std::string display_mode_applied;
    bool display_mode_pinned_by_host = false;
    crypto::PERM permission;
    // This generation's variable-refresh request, copied from its admission in alloc() and never
    // changed afterwards. An input to reporting only; nothing here changes how frames are paced.
    vrr_policy::record_t vrr;

    std::list<crypto::command_entry_t> do_cmds;
    std::list<crypto::command_entry_t> undo_cmds;

    safe::mail_raw_t::event_t<bool> shutdown_event;
    // Raised by this session's encoder when it ends the stream because it can never produce a
    // picture for it. Held here so the raise outlives the encoder: the mail keeps only weak handles.
    safe::mail_raw_t::event_t<bool> frame_conversion_failed;
    safe::signal_t controlEnd;
    // Requested from RTSP or the control thread; only the control thread
    // sends termination and acknowledges the session's final control use.
    std::atomic_bool graceful_stop_requested {false};

    std::atomic<session::state_e> state;

    // Declared last so destruction drains active sends before any session
    // fields are destroyed, including on an aborted start. Queued packets
    // retain only a permanently closed destination after this owner retires.
    stream_packets::owner_t packet_owner {this};
  };

  namespace {
    play_history::journal_t &history_journal(session_t &session) {
#ifdef POLARIS_TESTS
      if (session.history_fixture) return *session.history_fixture;
#endif
      return play_history::host();
    }

    void note_sent_frame(session_t &session, const video::packet_raw_t &packet,
                         stream_frame_feedback::send_disposition_e disposition) {
      using disposition_e = stream_frame_feedback::send_disposition_e;
      if (!packet.contains_captured_content || session.history_game_uuid.empty() ||
          session.history_started.load(std::memory_order_relaxed) ||
          (disposition != disposition_e::sent && disposition != disposition_e::batch_fallback)) return;
      std::lock_guard lock(session.history_mutex);
      if (session.media_retired || session.history_started.load(std::memory_order_relaxed)) return;
      history_journal(session).start(session.session_generation, session.history_game_uuid, session.device_uuid, session.device_name);
      session.history_started.store(true, std::memory_order_relaxed);
    }

    void retire_media(session_t &session) {
      std::lock_guard lock(session.history_mutex);
      if (session.media_retired) return;
      session.packet_owner.close();
      session.media_retired = true;
      if (session.history_started.load(std::memory_order_relaxed)) {
        history_journal(session).retire(session.session_generation);
      }
    }
  }  // namespace

  namespace session {
    bool uses_host_process(const session_t &session) {
#ifdef __linux__
      return !session.worker_connection_required &&
        !(session.launch_worker_connection_required && session.launch_worker_connection_required->load());
#else
      return true;
#endif
    }
    bool stops_when_host_exits(const session_t &session, bool host_running, bool peer_connected) {
      return uses_host_process(session) && !host_running && peer_connected;
    }
  }

#ifdef __linux__
  namespace {
    multiseat::input::moonlight_input_permissions_t
    multiseat_permissions(const crypto::PERM permission, bool worker_media) {
      return {
        .keyboard = !!(permission & crypto::PERM::input_kbd),
        .mouse = !!(permission & crypto::PERM::input_mouse),
        // The worker compositor consumes no native tablet descriptors. Apply
        // the same capability bound as profile allocation and RTSP DESCRIBE
        // without changing the client's retained authorization permissions.
        .touch = !worker_media && !!(permission & crypto::PERM::input_touch),
        .pen = !worker_media && !!(permission & crypto::PERM::input_pen),
        .controller = !!(permission & crypto::PERM::input_controller),
      };
    }

    void close_multiseat_input(session_t &session) noexcept {
      retire_media(session);
      bool finish_launch = false;
      {
        std::scoped_lock lock {session.multiseat_input_binding_mutex};
        session.multiseat_input_selection_closed = true;
        session.worker_connection.reset();
        if (!session.multiseat_input) {
          return;
        }
        session.multiseat_input->close();
        if (!session.multiseat_launch_finished) {
          session.multiseat_launch_finished = true;
          finish_launch = true;
        }
      }
      if (finish_launch) {
        rtsp_stream::launch_session_finish(
          session.launch_session_id,
          session.launch_lifecycle_generation
        );
      }
    }

    void route_session_input(
      session_t *session,
      std::vector<std::uint8_t> plaintext
    ) {
      if (session->multiseat_input) {
        // Once a session selects multiseat, a closed or rejected route must
        // never fall through into the process-global singleton input path.
        (void) session->multiseat_input->route_input(
          std::span<const std::uint8_t> {plaintext.data(), plaintext.size()}
        );
        return;
      }
      input::passthrough(
        session->input,
        std::move(plaintext),
        session->permission
      );
    }

    void drain_multiseat_feedback(session_t *session) {
      if (!session->multiseat_input) {
        return;
      }

      // A controller slot coalesces pending state, but cap each control-loop
      // pass so continuously arriving feedback cannot starve ENet traffic.
      constexpr std::size_t maximum_feedback_per_pass = 32;
      for (std::size_t count = 0; count < maximum_feedback_per_pass; ++count) {
        const auto result = session->multiseat_input->drain_feedback();
        if (result !=
            multiseat::input::moonlight_session_drain_result_e::sent) {
          break;
        }
      }
    }
  }  // namespace
#else
  namespace {
    void route_session_input(
      session_t *session,
      std::vector<std::uint8_t> plaintext
    ) {
      input::passthrough(
        session->input,
        std::move(plaintext),
        session->permission
      );
    }
  }  // namespace
#endif

  /**
   * First part of cipher must be struct of type control_encrypted_t
   *
   * returns empty string_view on failure
   * returns string_view pointing to payload data
   */
  template<std::size_t max_payload_size>
  static inline std::string_view encode_control(session_t *session, const std::string_view &plaintext, std::array<std::uint8_t, max_payload_size> &tagged_cipher) {
    static_assert(
      max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size),
      "max_payload_size >= sizeof(control_encrypted_t) + sizeof(crypto::cipher::tag_size)"
    );

    if (session->config.controlProtocolType != 13) {
      return plaintext;
    }

    auto seq = session->control.seq++;

    auto &iv = session->control.outgoing_iv;
    if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'CH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 control stream messages
      // to be sent to each client before the IV repeats.
      iv.resize(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'C';  // Control stream
    } else {
      // Nvidia's old style encryption uses a 16-byte IV
      iv.resize(16);

      iv[0] = (std::uint8_t) seq;
    }

    auto packet = (control_encrypted_p) tagged_cipher.data();

    auto bytes = session->control.cipher.encrypt(plaintext, packet->payload(), &iv);
    if (bytes <= 0) {
      BOOST_LOG(error) << "Couldn't encrypt control data"sv;
      return {};
    }

    std::uint16_t packet_length = bytes + crypto::cipher::tag_size + sizeof(control_encrypted_t::seq);

    packet->encryptedHeaderType = util::endian::little(0x0001);
    packet->length = util::endian::little(packet_length);
    packet->seq = util::endian::little(seq);

    return std::string_view {(char *) tagged_cipher.data(), packet_length + sizeof(control_encrypted_t) - sizeof(control_encrypted_t::seq)};
  }

  int start_broadcast(broadcast_ctx_t &ctx);
  void end_broadcast(broadcast_ctx_t &ctx);

  static auto broadcast = safe::make_shared<broadcast_ctx_t>(start_broadcast, end_broadcast);

  void control_server_t::register_session(session_t &session) {
    auto lock = _sessions.lock();
    // The control thread may inspect this session as soon as it is published.
    // Give it a live deadline before insertion, and let that thread own all
    // subsequent ping updates instead of racing a later startup assignment.
    session.pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;
    _sessions->push_back(&session);
  }

  session_t *control_server_t::get_session(const net::peer_t peer, uint32_t connect_data) {
    {
      // Fast path - look up existing session by peer
      auto lg = _peer_to_session.lock();
      auto it = _peer_to_session->find(peer);
      if (it != _peer_to_session->end()) {
        return it->second;
      }
    }

    // Slow path - process new session
    TUPLE_2D(peer_port, peer_addr, platf::from_sockaddr_ex((sockaddr *) &peer->address.address));
    auto lg = _sessions.lock();
    for (auto pos = std::begin(*_sessions); pos != std::end(*_sessions); ++pos) {
      auto session_p = *pos;

      // Skip sessions that are already established
      if (session_p->control.peer) {
        continue;
      }

      // Identify the connection by the unique connect data if the client supports it.
      // Only fall back to IP address matching for clients without session ID support.
      if (session_p->config.mlFeatureFlags & ML_FF_SESSION_ID_V1) {
        if (session_p->control.connect_data != connect_data) {
          continue;
        } else {
          BOOST_LOG(debug) << "Initialized new control stream session by connect data match [v2]"sv;
        }
      } else {
        if (session_p->control.expected_peer_address != peer_addr) {
          continue;
        } else {
          BOOST_LOG(debug) << "Initialized new control stream session by IP address match [v1]"sv;
        }
      }

      // Once the control stream connection is established, RTSP session state can be torn down
      rtsp_stream::launch_session_clear(session_p->launch_session_id);

      session_p->control.peer = peer;

      // Use the local address from the control connection as the source address
      // for other communications to the client. This is necessary to ensure
      // proper routing on multi-homed hosts.
      auto local_address = platf::from_sockaddr((sockaddr *) &peer->localAddress.address);
      session_p->localAddress = boost::asio::ip::make_address(local_address);

      BOOST_LOG(debug) << "Control local address ["sv << local_address << ']';
      BOOST_LOG(debug) << "Control peer address ["sv << peer_addr << ':' << peer_port << ']';

      // Insert this into the map for O(1) lookups in the future
      auto ptslg = _peer_to_session.lock();
      _peer_to_session->emplace(peer, session_p);
      return session_p;
    }

    return nullptr;
  }

  /**
   * @brief Call the handler for a given control stream message.
   * @param type The message type.
   * @param session The session the message was received on.
   * @param payload The payload of the message.
   * @param reinjected `true` if this message is being reprocessed after decryption.
   */
  void control_server_t::call(std::uint16_t type, session_t *session, const std::string_view &payload, bool reinjected) {
    // If we are using the encrypted control stream protocol, drop any messages that come off the wire unencrypted
    if (session->config.controlProtocolType == 13 && !reinjected && type != packetTypes[IDX_ENCRYPTED]) {
      BOOST_LOG(error) << "Dropping unencrypted message on encrypted control stream: "sv << util::hex(type).to_string_view();
      return;
    }

    auto cb = _map_type_cb.find(type);
    if (cb == std::end(_map_type_cb)) {
      BOOST_LOG(debug)
        << "type [Unknown] { "sv << util::hex(type).to_string_view() << " }"sv << std::endl
        << "---data---"sv << std::endl
        << util::hex_vec(payload) << std::endl
        << "---end data---"sv;
    } else {
      cb->second(session, payload);
    }
  }

  namespace {
    std::int64_t steady_now_ns() {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()
      )
        .count();
    }

    void note_control_connected(session_t &session) {
      std::int64_t unset = 0;
      session.start_watch.control_connected_ns.compare_exchange_strong(unset, steady_now_ns());
    }

    void note_control_disconnected(session_t &session) {
      if (session.start_watch.control_connected_ns.load() == 0) {
        return;
      }
      std::int64_t unset = 0;
      session.start_watch.control_disconnected_ns.compare_exchange_strong(unset, steady_now_ns());
    }

    stream_start::control_timeline_t start_timeline(const session_t &session) {
      const auto connected = session.start_watch.control_connected_ns.load();
      const auto disconnected = session.start_watch.control_disconnected_ns.load();
      stream_start::control_timeline_t timeline;
      timeline.connected = connected != 0;
      timeline.disconnected = disconnected != 0;
      if (timeline.connected && timeline.disconnected && disconnected >= connected) {
        timeline.connected_for = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::nanoseconds {disconnected - connected}
        );
      }
      timeline.any_ping = session.start_watch.pinged.load();
      return timeline;
    }
  }  // namespace

  /// The codec a session negotiated, by the id stream_stats and the logs use.
  std::string_view session_codec_name(const session_t &session) {
    const auto format = session.config.monitor.videoFormat;
    return format == video::VIDEO_FORMAT_PYROWAVE ? "pyrowave"sv :
           format == 2                             ? "av1"sv :
           format == 1                             ? "hevc"sv :
                                                     "h264"sv;
  }

  void control_server_t::iterate(std::chrono::milliseconds timeout) {
    ENetEvent event;
    auto res = enet_host_service(_host.get(), &event, timeout.count());

    if (res > 0) {
      if (consume_retiring_peer_event(event)) {
        return;
      }

      auto session = get_session(event.peer, event.data);
      if (!session) {
        BOOST_LOG(warning) << "Rejected connection from ["sv << platf::from_sockaddr((sockaddr *) &event.peer->address.address) << "]: it's not properly set up"sv;
        enet_peer_disconnect_now(event.peer, 0);

        return;
      }

      session->pingTimeout = std::chrono::steady_clock::now() + config::stream.ping_timeout;

      switch (event.type) {
        case ENET_EVENT_TYPE_RECEIVE:
          {
            net::packet_t packet {event.packet};

            if (!control_packet_carries_type(packet->dataLength)) {
              BOOST_LOG(warning) << "Control: dropping packet too short to carry a type"sv;
              break;
            }

            auto type = *(std::uint16_t *) packet->data;
            std::string_view payload {(char *) packet->data + sizeof(type), packet->dataLength - sizeof(type)};

            call(type, session, payload, false);
          }
          break;
        case ENET_EVENT_TYPE_CONNECT:
          BOOST_LOG(info) << "CLIENT CONNECTED"sv;
          note_control_connected(*session);
          break;
        case ENET_EVENT_TYPE_DISCONNECT:
          BOOST_LOG(info) << "CLIENT DISCONNECTED"sv;
          note_control_disconnected(*session);
          // No more clients to send video data to ^_^
          if (session->state == session::state_e::RUNNING) {
            session::stop(*session);
          }
          break;
        case ENET_EVENT_TYPE_NONE:
          break;
      }
    }
  }

  namespace fec {
    using rs_t = util::safe_ptr<reed_solomon, [](reed_solomon *rs) {
      reed_solomon_release(rs);
    }>;

    struct fec_t {
      size_t data_shards;
      size_t nr_shards;
      size_t percentage;

      size_t blocksize;
      size_t prefixsize;
      util::buffer_t<char> shards;
      util::buffer_t<char> headers;
      util::buffer_t<uint8_t *> shards_p;

      std::vector<platf::buffer_descriptor_t> payload_buffers;

      char *data(size_t el) {
        return (char *) shards_p[el];
      }

      char *prefix(size_t el) {
        return prefixsize ? &headers[el * prefixsize] : nullptr;
      }

      size_t size() const {
        return nr_shards;
      }
    };

    static fec_t encode(const std::string_view &payload, size_t blocksize, size_t fecpercentage, size_t minparityshards, size_t prefixsize) {
      auto payload_size = payload.size();

      auto pad = payload_size % blocksize != 0;

      auto aligned_data_shards = payload_size / blocksize;
      auto data_shards = aligned_data_shards + (pad ? 1 : 0);
      auto parity_shards = (data_shards * fecpercentage + 99) / 100;

      // increase the FEC percentage for this frame if the parity shard minimum is not met
      if (parity_shards < minparityshards && fecpercentage != 0) {
        parity_shards = minparityshards;
        fecpercentage = (100 * parity_shards) / data_shards;

        BOOST_LOG(verbose) << "Increasing FEC percentage to "sv << fecpercentage << " to meet parity shard minimum"sv << std::endl;
      }

      auto nr_shards = data_shards + parity_shards;

      // If we need to store a zero-padded data shard, allocate that first to
      // to keep the shards in order and reduce buffer fragmentation
      auto parity_shard_offset = pad ? 1 : 0;
      util::buffer_t<char> shards {(parity_shard_offset + parity_shards) * blocksize};
      util::buffer_t<uint8_t *> shards_p {nr_shards};
      std::vector<platf::buffer_descriptor_t> payload_buffers;
      payload_buffers.reserve(2);

      // Point into the payload buffer for all except the final padded data shard
      auto next = std::begin(payload);
      for (auto x = 0; x < aligned_data_shards; ++x) {
        shards_p[x] = (uint8_t *) next;
        next += blocksize;
      }
      payload_buffers.emplace_back(std::begin(payload), aligned_data_shards * blocksize);

      // If the last data shard needs to be zero-padded, we must use the shards buffer
      if (pad) {
        shards_p[aligned_data_shards] = (uint8_t *) &shards[0];

        // GCC doesn't figure out that std::copy_n() can be replaced with memcpy() here
        // and ends up compiling a horribly slow element-by-element copy loop, so we
        // help it by using memcpy()/memset() directly.
        auto copy_len = std::min<size_t>(blocksize, std::end(payload) - next);
        std::memcpy(shards_p[aligned_data_shards], next, copy_len);
        if (copy_len < blocksize) {
          // Zero any additional space after the end of the payload
          std::memset(shards_p[aligned_data_shards] + copy_len, 0, blocksize - copy_len);
        }
      }

      // Add a payload buffer describing the shard buffer
      payload_buffers.emplace_back(std::begin(shards), shards.size());

      if (fecpercentage != 0) {
        // Point into our allocated buffer for the parity shards
        for (auto x = 0; x < parity_shards; ++x) {
          shards_p[data_shards + x] = (uint8_t *) &shards[(parity_shard_offset + x) * blocksize];
        }

        // packets = parity_shards + data_shards
        rs_t rs {reed_solomon_new(data_shards, parity_shards)};

        reed_solomon_encode(rs.get(), shards_p.begin(), nr_shards, blocksize);
      }

      return {
        data_shards,
        nr_shards,
        fecpercentage,
        blocksize,
        prefixsize,
        std::move(shards),
        util::buffer_t<char> {nr_shards * prefixsize},
        std::move(shards_p),
        std::move(payload_buffers),
      };
    }
  }  // namespace fec

  /**
   * @brief Combines two buffers and inserts new buffers at each slice boundary of the result.
   * @param insert_size The number of bytes to insert.
   * @param slice_size The number of bytes between insertions.
   * @param data1 The first data buffer.
   * @param data2 The second data buffer.
   */
  /**
   * @brief Combines two buffers and inserts new buffers at each slice boundary, writing into a reusable output buffer.
   * @param result The reusable output buffer (will be resized, not reallocated if capacity suffices).
   * @param insert_size The number of bytes to insert.
   * @param slice_size The number of bytes between insertions.
   * @param data1 The first data buffer.
   * @param data2 The second data buffer.
   */
  void concat_and_insert_into(std::vector<uint8_t> &result, uint64_t insert_size, uint64_t slice_size, const std::string_view &data1, const std::string_view &data2) {
    auto data_size = data1.size() + data2.size();
    auto pad = data_size % slice_size != 0;
    auto elements = data_size / slice_size + (pad ? 1 : 0);

    result.resize(elements * insert_size + data_size);

    auto next = std::begin(data1);
    auto end = std::end(data1);
    for (auto x = 0; x < elements; ++x) {
      void *p = &result[x * (insert_size + slice_size)];

      // For the last iteration, only copy to the end of the data
      if (x == elements - 1) {
        slice_size = data_size - (x * slice_size);
      }

      // Test if this slice will extend into the next buffer
      if (next + slice_size > end) {
        // Copy the first portion from the first buffer
        auto copy_len = end - next;
        std::memcpy((char *) p + insert_size, next, copy_len);

        // Copy the remaining portion from the second buffer
        next = std::begin(data2);
        end = std::end(data2);
        std::memcpy((char *) p + copy_len + insert_size, next, slice_size - copy_len);
        next += slice_size - copy_len;
      } else {
        std::memcpy((char *) p + insert_size, next, slice_size);
        next += slice_size;
      }
    }
  }

  /**
   * @brief Replaces the first occurrence of a pattern in the source, writing into a reusable output buffer.
   * @param result The reusable output buffer (will be resized, not reallocated if capacity suffices).
   * @param original The source data.
   * @param old The pattern to find.
   * @param _new The replacement pattern.
   */
  void replace_into(std::vector<uint8_t> &result, const std::string_view &original, const std::string_view &old, const std::string_view &_new) {
    auto begin = std::begin(original);
    auto end = std::end(original);
    auto match = std::search(begin, end, std::begin(old), std::end(old));

    if (match == end) {
      // No match — copy original as-is
      result.resize(original.size());
      std::memcpy(result.data(), original.data(), original.size());
      return;
    }

    auto prefix_len = match - begin;
    auto suffix_start = match + old.size();
    auto suffix_len = end - suffix_start;

    result.resize(prefix_len + _new.size() + suffix_len);
    std::memcpy(result.data(), begin, prefix_len);
    std::memcpy(result.data() + prefix_len, _new.data(), _new.size());
    std::memcpy(result.data() + prefix_len + _new.size(), suffix_start, suffix_len);
  }

  /**
   * @brief Pass gamepad feedback data back to the client.
   * @param session The session object.
   * @param msg The message to pass.
   * @return 0 on success.
   */
  int send_feedback_msg(session_t *session, platf::gamepad_feedback_msg_t &msg) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send gamepad feedback data, still waiting for PING from Moonlight"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    std::string payload;
    if (msg.type == platf::gamepad_feedback_e::rumble) {
      control_rumble_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble;

      plaintext.useless = 0xC0FFEE;
      plaintext.id = util::endian::little(msg.id);
      plaintext.lowfreq = util::endian::little(data.lowfreq);
      plaintext.highfreq = util::endian::little(data.highfreq);

      BOOST_LOG(verbose) << "Rumble: "sv << msg.id << " :: "sv << util::hex(data.lowfreq).to_string_view() << " :: "sv << util::hex(data.highfreq).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::rumble_triggers) {
      control_rumble_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_RUMBLE_TRIGGER_DATA];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rumble_triggers;

      plaintext.id = util::endian::little(msg.id);
      plaintext.left = util::endian::little(data.left_trigger);
      plaintext.right = util::endian::little(data.right_trigger);

      BOOST_LOG(verbose) << "Rumble triggers: "sv << msg.id << " :: "sv << util::hex(data.left_trigger).to_string_view() << " :: "sv << util::hex(data.right_trigger).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_motion_event_state) {
      control_set_motion_event_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_MOTION_EVENT];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.motion_event_state;

      plaintext.id = util::endian::little(msg.id);
      plaintext.reportrate = util::endian::little(data.report_rate);
      plaintext.type = data.motion_type;

      BOOST_LOG(verbose) << "Motion event state: "sv << msg.id << " :: "sv << util::hex(data.report_rate).to_string_view() << " :: "sv << util::hex(data.motion_type).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_rgb_led) {
      control_set_rgb_led_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_RGB_LED];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      auto &data = msg.data.rgb_led;

      plaintext.id = util::endian::little(msg.id);
      plaintext.r = data.r;
      plaintext.g = data.g;
      plaintext.b = data.b;

      BOOST_LOG(verbose) << "RGB: "sv << msg.id << " :: "sv << util::hex(data.r).to_string_view() << util::hex(data.g).to_string_view() << util::hex(data.b).to_string_view();
      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else if (msg.type == platf::gamepad_feedback_e::set_adaptive_triggers) {
      control_adaptive_triggers_t plaintext;
      plaintext.header.type = packetTypes[IDX_SET_ADAPTIVE_TRIGGERS];
      plaintext.header.payloadLength = sizeof(plaintext) - sizeof(control_header_v2);

      plaintext.id = util::endian::little(msg.id);
      plaintext.event_flags = msg.data.adaptive_triggers.event_flags;
      plaintext.type_left = msg.data.adaptive_triggers.type_left;
      std::ranges::copy(msg.data.adaptive_triggers.left, plaintext.left);
      plaintext.type_right = msg.data.adaptive_triggers.type_right;
      std::ranges::copy(msg.data.adaptive_triggers.right, plaintext.right);

      std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
        encrypted_payload;

      payload = encode_control(session, util::view(plaintext), encrypted_payload);
    } else {
      BOOST_LOG(error) << "Unknown gamepad feedback message type"sv;
      return -1;
    }

    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send gamepad feedback to ["sv << addr << ':' << port << ']';

      return -1;
    }

    return 0;
  }

  int send_hdr_mode(session_t *session, video::hdr_info_t hdr_info) {
    if (!session->control.peer) {
      BOOST_LOG(warning) << "Couldn't send HDR mode, still waiting for PING from Moonlight"sv;
      // Still waiting for PING from Moonlight
      return -1;
    }

    control_hdr_mode_t plaintext {};
    plaintext.header.type = packetTypes[IDX_HDR_MODE];
    plaintext.header.payloadLength = sizeof(control_hdr_mode_t) - sizeof(control_header_v2);

    plaintext.enabled = hdr_info->enabled;
    plaintext.metadata = hdr_info->metadata;

    std::array<std::uint8_t, sizeof(control_encrypted_t) + crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) + crypto::cipher::tag_size>
      encrypted_payload;

    auto payload = encode_control(session, util::view(plaintext), encrypted_payload);
    if (session->broadcast_ref->control_server.send(payload, session->control.peer)) {
      TUPLE_2D(port, addr, platf::from_sockaddr_ex((sockaddr *) &session->control.peer->address.address));
      BOOST_LOG(warning) << "Couldn't send HDR mode to ["sv << addr << ':' << port << ']';

      return -1;
    }

    BOOST_LOG(debug) << "Sent HDR mode: " << hdr_info->enabled;
    return 0;
  }

  void record_network_stats(const std::string &client_ip,
                            double latency_ms,
                            double control_packet_loss,
                            std::uint64_t bytes_sent) {
    if (client_ip.empty()) {
      stream_stats::update_control_channel_stats(latency_ms, control_packet_loss, bytes_sent);
    } else {
      stream_stats::update_control_channel_stats(client_ip, latency_ms, control_packet_loss, bytes_sent);
    }
  }

  /// NVST_DISCONN_SERVER_TERMINATED_CLOSED: the host ended the stream, and nothing went wrong.
  constexpr std::uint32_t termination_closed = 0x80030023;
  /// NVST_DISCONN_SERVER_VIDEO_ENCODER_CONVERT_INPUT_FRAME_FAILED, which Moonlight clients read as
  /// ML_ERROR_FRAME_CONVERSION: a fatal video encoding error, not a connection to take back.
  constexpr std::uint32_t termination_frame_conversion_failed = 0x800e9403;

  /**
   * What the control thread tells the client as it retires a stopping session, or nothing for a stop
   * that only disconnects it.
   *
   * An encoder that can never produce a picture for the stream says so on the session's mail before
   * the stream ends, and that stop is answered with the frame conversion code whether or not anyone
   * asked for a graceful one. A bare disconnect is what a Moonlight client reads as a dropped
   * connection: it reconnected into the same refusal until it ran out of attempts.
   */
  std::optional<std::uint32_t> control_termination_code(session_t &session) {
    if (session.frame_conversion_failed && session.frame_conversion_failed->peek()) {
      return termination_frame_conversion_failed;
    }
    if (session.graceful_stop_requested.load(std::memory_order_acquire)) {
      return termination_closed;
    }
    return std::nullopt;
  }

  // ENet, sequence numbers and control encryption are owned by the control
  // thread. Stop callers only request termination; they never send it directly.
  // Returns whether the termination was queued, which ENet allows only on a connected peer.
  bool send_control_termination(control_server_t *server, session_t *session, std::uint32_t code) {
    if (!session->control.peer) return false;

    control_terminate_t plaintext {};
    plaintext.header.type = packetTypes[IDX_TERMINATION];
    plaintext.header.payloadLength = sizeof(plaintext.ec);
    plaintext.ec = util::endian::big<std::uint32_t>(code);
    std::array<std::uint8_t, sizeof(control_encrypted_t) +
      crypto::cipher::round_to_pkcs7_padded(sizeof(plaintext)) +
      crypto::cipher::tag_size> encrypted_payload;
    auto payload = encode_control(session, util::view(plaintext), encrypted_payload);
    if (server->send(payload, session->control.peer)) {
      BOOST_LOG(warning) << "Couldn't send control termination";
      return false;
    }
    server->flush();
    return true;
  }

  /// How long a peer that was sent a termination has to acknowledge it before it is dropped.
  constexpr auto control_termination_linger = 500ms;

  /**
   * The control thread's turn for one published session as it ends: true once the session is
   * retired, after which the caller erases it from the published list and raises controlEnd.
   *
   * A session whose host app has exited is stopped gracefully. A stopping session is told how its
   * stream ended when it has an answer, and its peer is then given until the linger to read it; a
   * stop that only disconnects still closes the connection at once.
   */
  bool retire_ending_control_session(control_server_t *server, session_t *session, bool host_running, std::chrono::steady_clock::time_point now) {
    if (session::stops_when_host_exits(*session, host_running, session->control.peer != nullptr)) {
      session::graceful_stop(*session);
    }

    if (now > session->pingTimeout) {
      auto address = session->control.peer ? platf::from_sockaddr((sockaddr *) &session->control.peer->address.address) : session->control.expected_peer_address;
      BOOST_LOG(info) << address << ": Ping Timeout"sv;
      session::stop(*session);
    }

    if (session->state.load(std::memory_order_acquire) != session::state_e::STOPPING) {
      return false;
    }

    const auto code = control_termination_code(*session);
    const bool told = code && send_control_termination(server, session, *code);

    if (session->control.peer) {
      {
        auto ptslg = server->_peer_to_session.lock();
        server->_peer_to_session->erase(session->control.peer);
      }

      // A peer that was not told is no live connection of this session's to keep: ENet may
      // already have reset it after the client's own disconnect, ready for the next connection.
      if (told) {
        server->retire_peer_after_termination(session->control.peer, now + control_termination_linger);
      } else {
        enet_peer_disconnect_now(session->control.peer, 0);
      }
    }

    return true;
  }

  void controlBroadcastThread(control_server_t *server) {
    server->map(packetTypes[IDX_PERIODIC_PING], [](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_PERIODIC_PING]"sv;

      // ENet maintains RTT and a loss EWMA for its reliable, low-rate control
      // channel. RTT is shared-path evidence; the loss EWMA is not video loss.
      if (!session->control.peer) {
        return;
      }

      const double rtt_ms = (double) session->control.peer->roundTripTime;
      const double loss_pct = stream_stats::packet_loss_percent(
        session->control.peer->packetLoss,
        ENET_PEER_PACKET_LOSS_SCALE);

      const auto client_ip = platf::from_sockaddr((sockaddr *) &session->control.peer->address.address);
      record_network_stats(client_ip, rtt_ms, loss_pct, 0);
      if (adaptive_bitrate::is_enabled()) {
        adaptive_bitrate::update_rtt(rtt_ms);
      }
    });

    server->map(packetTypes[IDX_START_A], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_A]"sv;
    });

    server->map(packetTypes[IDX_START_B], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_START_B]"sv;
    });

    server->map(packetTypes[IDX_LOSS_STATS], [&](session_t *session, const std::string_view &payload) {
      const auto decoded = decode_loss_stats(payload);
      if (!decoded.present) {
        BOOST_LOG(warning) << "Control: loss stats packet carries "sv << payload.size()
                           << " bytes, too few for its "sv << loss_stats_record_size << "-byte record"sv;
        return;
      }

      auto count = decoded.count;
      std::chrono::milliseconds t {decoded.time_ms};

      auto lastGoodFrame = decoded.last_good_frame;

      BOOST_LOG(verbose)
        << "type [IDX_LOSS_STATS]"sv << std::endl
        << "---begin stats---" << std::endl
        << "loss count since last report [" << count << ']' << std::endl
        << "time in milli since last report [" << t.count() << ']' << std::endl
        << "last good frame [" << lastGoodFrame << ']' << std::endl
        << "---end stats---";

      double rtt_ms = 0.0;
      std::string client_ip;
      if (session->control.peer) {
        rtt_ms = (double) session->control.peer->roundTripTime;
        client_ip = platf::from_sockaddr((sockaddr *) &session->control.peer->address.address);
      }

      // IDX_LOSS_STATS reports a lost-packet count and elapsed milliseconds,
      // not a total-packet denominator. Dividing count by time manufactured a
      // percentage, so retain RTT and wait for quantified media telemetry.
      record_network_stats(client_ip, rtt_ms, 0.0, 0);
      if (adaptive_bitrate::is_enabled() && t.count() > 0 && session->control.peer) {
        adaptive_bitrate::update_rtt(rtt_ms);
      }
    });

    // Client -> host 0x5502 is selective FEC feedback; the same numeric ID in
    // the opposite direction remains Set RGB LED. Both dispatch paths strip
    // their control header before this callback, retaining existing auth/GCM.
    server->map(fec_status::packet_type, [](session_t *session, const std::string_view &payload) {
      if (!(session->config.mlFeatureFlags & fec_status::client_feature_flag)) {
        return;
      }
      const auto received_at = std::chrono::steady_clock::now();
      const auto accepted = stream_stats::record_client_fec_feedback(
        session->session_generation, payload, received_at);
      // Do not take the controller lock while holding stats_mutex. Only an
      // accepted, nonduplicate selective report can refresh this evidence.
      if (accepted == fec_status::refusal_e::none) {
        const auto parsed = fec_status::parse(payload, session->config.mlFeatureFlags);
        if (parsed.block && parsed.block->rank_deficit_shards() > 0) {
          adaptive_bitrate::note_fec_partial_deficit(session->session_generation, received_at);
        }
      }
    });

    // Protocol13's dispatcher rejects plaintext before any callback and only reinjects after GCM.
    // Session-ID mapping and negotiated encrypted control are required at admission.
    server->map(stream_native_reception::packet_type, [](session_t *session, const std::string_view &payload) {
      const bool dispatch = !(session->state.load() != session::state_e::RUNNING || !session->control.peer ||
          !session->native_reception || !stream_native_reception::negotiated(true,
            session->config.native_reception_enabled, "1", 1, session->config.mlFeatureFlags,
            session->config.controlProtocolType, session->config.encryptionFlagsEnabled));
      // One admission value copy on both paths. accept releases native/frame locks before the
      // nonblocking controller inspection; no policy, writer or recorder can affect admission.
      const auto now = std::chrono::steady_clock::now();
      stream_native_reception::admission_trace_t observed;
      if (dispatch) session->native_reception->accept(payload, true, now, &observed);
      else observed.received_steady_ns = vrr_trace::ns(now).value_or(-1);
      const native_video_signal::caller_t caller {session->session_generation,
        session->state.load() == session::state_e::RUNNING,
        session->watch_only || session->vrr.watch_or_input_only,
        stream_native_reception::negotiated(true, session->config.native_reception_enabled, "1", 1,
          session->config.mlFeatureFlags, session->config.controlProtocolType, session->config.encryptionFlagsEnabled),
        dispatch, (session->config.encryptionFlagsEnabled & SS_ENC_VIDEO) != 0};
      // Control authentication and the actual media-encryption flag remain separate from permission.
      const auto context = dispatch ? adaptive_bitrate::inspect_native_context(
        session->session_generation, session->session_token) : native_video_signal::context_t {};
      auto signal = native_video_signal::project(observed, caller, context);
      auto publication_reason = native_video_signal::reason_e::scope_changed;
      const bool published = session->native_reception &&
        session->native_reception->publish_signal(signal, std::nullopt, &publication_reason);
      if (signal.admitted && !published) {
        signal.inspection_ready = false;
        signal.reason = publication_reason;
      }
      if (dispatch) {
        const auto owner = session->native_reception;
        adaptive_bitrate::update_native_signal(owner, session->session_token,
          session->frame_submission_launch_nonce, signal, published, [&] {
            return session->state.load() == session::state_e::RUNNING && session->control.peer &&
              session->native_reception == owner && session->session_generation == signal.generation &&
              !session->watch_only && !session->vrr.watch_or_input_only &&
              stream_native_reception::negotiated(true, session->config.native_reception_enabled, "1", 1,
                session->config.mlFeatureFlags, session->config.controlProtocolType, session->config.encryptionFlagsEnabled);
          });
      }
      if (!vrr_trace::enabled()) return; // Internal typed readback is already available with trace off.
      stream_native_reception::trace::callback_t facts;
      facts.dispatched = dispatch;
      facts.generation = session->session_generation;
      facts.trace_scope = session->native_reception_trace_scope;
      facts.callback = vrr_trace::next_id();
      // The same ENet peer RTT IDX_PERIODIC_PING reads, in this control callback that owns the peer.
      if (session->control.peer) facts.enet_smoothed_rtt_ms = session->control.peer->roundTripTime;
      stream_native_reception::trace::emit(observed, facts, [](const vrr_trace::event_t &row) { vrr_trace::record(row); });
      stream_native_reception::trace::emit_signal(signal, published, facts, [](const vrr_trace::event_t &row) { vrr_trace::record(row); });
    });

    server->map(packetTypes[IDX_REQUEST_IDR_FRAME], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_REQUEST_IDR_FRAME]"sv;

      stream_stats::record_idr_request();
      session->video.idr_events->raise(true);
    });

    server->map(packetTypes[IDX_INVALIDATE_REF_FRAMES], [&](session_t *session, const std::string_view &payload) {
      const auto frames = decode_invalidate_ref_frames(payload);
      if (!frames.present) {
        BOOST_LOG(warning) << "Control: invalidate ref frames packet carries "sv << payload.size()
                           << " bytes, too few for its "sv << invalidate_ref_frames_record_size << "-byte record"sv;
        return;
      }

      auto firstFrame = frames.first_frame;
      auto lastFrame = frames.last_frame;

      BOOST_LOG(debug)
        << "type [IDX_INVALIDATE_REF_FRAMES]"sv << std::endl
        << "firstFrame [" << firstFrame << ']' << std::endl
        << "lastFrame [" << lastFrame << ']';

      stream_stats::record_invalidate_ref_frames_request();
      session->video.invalidate_ref_frames_events->raise(std::make_pair(firstFrame, lastFrame));
    });

    server->map(packetTypes[IDX_INPUT_DATA], [&](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_INPUT_DATA]"sv;

      const auto decoded = decode_input_cipher(payload);
      if (!decoded.has_length) {
        BOOST_LOG(warning) << "Control: input packet is too small to carry a cipher length"sv;
        return;
      }

      auto tagged_cipher_length = decoded.declared_length;

      // Signed, and straight off the wire: a negative value widens to SIZE_MAX
      // and an overlong one runs off the end of the receive buffer.
      if (!decoded.fits) {
        BOOST_LOG(warning) << "Control: input packet declares "sv << tagged_cipher_length
                           << " cipher bytes but only "sv << payload.size() << " arrived"sv;
        return;
      }

      std::string_view tagged_cipher {decoded.cipher};

      std::vector<uint8_t> plaintext;

      auto &cipher = session->control.cipher;
      auto &iv = session->control.legacy_input_enc_iv;
      if (cipher.decrypt(tagged_cipher, plaintext, &iv)) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      // Guarded by the arrived size too: the declared length alone would let a
      // short packet copy from before the start of the buffer.
      if (payload.size() >= 16 && tagged_cipher_length >= 16 + static_cast<std::int32_t>(iv.size())) {
        std::copy(payload.end() - 16, payload.end(), std::begin(iv));
      }

      route_session_input(session, std::move(plaintext));
    });

    server->map(packetTypes[IDX_EXEC_SERVER_CMD], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(debug) << "type [IDX_EXEC_SERVER_CMD]"sv;
      if (!session::uses_host_process(*session)) return;

      if (!(session->permission & crypto::PERM::server_cmd)) {
        BOOST_LOG(debug) << "Permission Exec Server Cmd deined for [" << session->device_name << "]";
        return;
      }

      const auto command = decode_server_cmd_index(payload);
      if (!command.present) {
        BOOST_LOG(warning) << "Control: server command packet is too small to carry a command index"sv;
        return;
      }

      uint8_t cmdIndex = command.index;

      if (cmdIndex < config::sunshine.server_cmds.size()) {
        const auto& cmd = config::sunshine.server_cmds[cmdIndex];
        BOOST_LOG(info) << "Executing server command: " << cmd.cmd_name;

        auto exec_thread = std::thread([&cmd]{
          std::error_code ec;
          auto env = proc::proc.get_env();
          boost::filesystem::path working_dir = proc::find_working_directory(cmd.cmd_val, env);
          auto child = platf::run_command(cmd.elevated, true, cmd.cmd_val, working_dir, env, nullptr, ec, nullptr);

          if (ec) {
            BOOST_LOG(error) << "Failed to execute server command: " << ec.message();
          } else {
            child.detach();
          }
        });

        exec_thread.detach();
      } else {
        BOOST_LOG(error) << "Invalid server command index: " << (int)cmdIndex;
      }
    });

    server->map(packetTypes[IDX_SET_CLIPBOARD], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(info) << "type [IDX_SET_CLIPBOARD]: "sv << payload << " size: " << payload.size();

      if (!(session->permission & crypto::PERM::clipboard_set)) {
        BOOST_LOG(debug) << "Permission Clipboard Set deined for [" << session->device_name << "]";
        return;
      }
    });

    server->map(packetTypes[IDX_FILE_TRANSFER_NONCE_REQUEST], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(info) << "type [IDX_FILE_TRANSFER_NONCE_REQUEST]: "sv << payload << " size: " << payload.size();

      if (!(session->permission & crypto::PERM::file_upload)) {
        BOOST_LOG(debug) << "Permission File Upload deined for [" << session->device_name << "]";
        return;
      }
    });

    server->map(packetTypes[IDX_ENCRYPTED], [server](session_t *session, const std::string_view &payload) {
      BOOST_LOG(verbose) << "type [IDX_ENCRYPTED]"sv;

      // The header starts two bytes before the payload: the dispatcher already
      // consumed the type field that opens it. Check it is there before reading.
      const auto wrapper = decode_encrypted_control(payload);
      if (!wrapper.header_present) {
        BOOST_LOG(warning) << "Control: encrypted packet is too small for its own header"sv;
        return;
      }

      auto length = wrapper.length;
      auto seq = wrapper.seq;

      if (wrapper.runt) {
        BOOST_LOG(warning) << "Control: Runt packet"sv;
        return;
      }

      // length is the peer's claim about its own packet. Without bounding it by
      // what actually arrived, the decrypt below runs off the receive buffer
      // before the tag check can reject anything.
      if (!wrapper.fits) {
        BOOST_LOG(warning) << "Control: encrypted packet declares "sv << length
                           << " bytes but only "sv << payload.size() << " arrived"sv;
        return;
      }

      std::string_view tagged_cipher {wrapper.cipher};

      auto &cipher = session->control.cipher;
      auto &iv = session->control.incoming_iv;
      if (session->config.encryptionFlagsEnabled & SS_ENC_CONTROL_V2) {
        // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
        // Section 8.2.1. The sequence number is our "invocation" field and the 'CC' in the
        // high bytes is the "fixed" field. Because each client provides their own unique
        // key, our values in the fixed field need only uniquely identify each independent
        // use of the client's key with AES-GCM in our code.
        //
        // The sequence number is 32 bits long which allows for 2^32 control stream messages
        // to be received from each client before the IV repeats.
        iv.resize(12);
        std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
        iv[10] = 'C';  // Client originated
        iv[11] = 'C';  // Control stream
      } else {
        // Nvidia's old style encryption uses a 16-byte IV
        iv.resize(16);

        iv[0] = (std::uint8_t) seq;
      }

      std::vector<uint8_t> plaintext;
      if (cipher.decrypt(tagged_cipher, plaintext, &iv)) {
        // something went wrong :(

        BOOST_LOG(error) << "Failed to verify tag"sv;

        session::stop(*session);
        return;
      }

      auto type = *(std::uint16_t *) plaintext.data();
      std::string_view next_payload {(char *) plaintext.data() + 4, plaintext.size() - 4};

      if (type == packetTypes[IDX_ENCRYPTED]) {
        BOOST_LOG(error) << "Bad packet type [IDX_ENCRYPTED] found"sv;
        session::stop(*session);
        return;
      }

      // IDX_INPUT_DATA callback will attempt to decrypt unencrypted data, therefore we need pass it directly
      if (type == packetTypes[IDX_INPUT_DATA]) {
        plaintext.erase(std::begin(plaintext), std::begin(plaintext) + 4);
        route_session_input(session, std::move(plaintext));
      } else {
        server->call(type, session, next_payload, true);
      }
    });

    // This thread handles latency-sensitive control messages
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    // Check for both the full shutdown event and the shutdown event for this
    // broadcast to ensure we can inform connected clients of our graceful
    // termination when we shut down.
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    while (!shutdown_event->peek() && !broadcast_shutdown_event->peek()) {
      bool has_active_session = false;
      const bool host_running = proc::proc.running() != 0;

      {
        auto lg = server->_sessions.lock();

        auto now = std::chrono::steady_clock::now();

        KITTY_WHILE_LOOP(auto pos = std::begin(*server->_sessions), pos != std::end(*server->_sessions), {
          // Don't perform additional session processing if we're shutting down
          if (shutdown_event->peek() || broadcast_shutdown_event->peek()) {
            break;
          }

          auto session = *pos;

          if (retire_ending_control_session(server, session, host_running, now)) {
            pos = server->_sessions->erase(pos);
            session->controlEnd.raise(true);
            continue;
          }

          if (session->control.peer) {
            has_active_session = true;

#ifdef __linux__
            drain_multiseat_feedback(session);
#endif
            auto &feedback_queue = session->control.feedback_queue;
            while (feedback_queue->peek()) {
              auto feedback_msg = feedback_queue->pop();

              send_feedback_msg(session, *feedback_msg);
            }

            auto &hdr_queue = session->control.hdr_queue;
            while (session->control.peer && hdr_queue->peek()) {
              auto hdr_info = hdr_queue->pop();

              send_hdr_mode(session, std::move(hdr_info));
            }
          }

          ++pos;
        })
      }

      // The broadcaster owns this loop's lifetime. Its first worker can be
      // inserted after the thread starts, with no host process running. Stay
      // available until broadcaster shutdown; host exit stops only its own
      // connected sessions above, while pending peers retain their timeout.

      // Use a short timeout during active streaming for responsive feedback/HDR dispatch, and
      // while a peer told its stream ended has a deadline to keep.
      // When idle, use a longer timeout to reduce unnecessary CPU wakeups.
      server->expire_retiring_peers(std::chrono::steady_clock::now());
      server->iterate(has_active_session || server->has_retiring_peers() ? 5ms : 100ms);
    }

    // Retire every remaining session before acknowledging final control use.
    {
      const auto deadline = std::chrono::steady_clock::now() + control_termination_linger;
      auto lg = server->_sessions.lock();
      while (!server->_sessions->empty()) {
        auto session = server->_sessions->back();
        const bool told = send_control_termination(server, session, control_termination_code(*session).value_or(termination_closed));
        server->_sessions->pop_back();
        if (session->control.peer) {
          {
            auto peers = server->_peer_to_session.lock();
            server->_peer_to_session->erase(session->control.peer);
          }
          if (told) {
            server->retire_peer_after_termination(session->control.peer, deadline);
          }
        }
        session->shutdown_event->raise(true);
        session->controlEnd.raise(true);
      }
    }

    // The broadcast's ENet host goes with this thread and disconnects every peer at once. Give the
    // peers told above, and any still retiring from an earlier turn, until their deadline to read
    // their termination first.
    server->drain_retiring_peers();
  }

  void recvThread(broadcast_ctx_t &ctx) {
    std::map<av_session_id_t, message_queue_t> peer_to_video_session;
    std::map<av_session_id_t, message_queue_t> peer_to_audio_session;

    auto &video_sock = ctx.video_sock;
    auto &audio_sock = ctx.audio_sock;

    auto &message_queue_queue = ctx.message_queue_queue;
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

    auto &io = ctx.io_context;

    udp::endpoint peer;

    std::array<char, 2048> buf[2];
    std::function<void(const boost::system::error_code, size_t)> recv_func[2];

    auto populate_peer_to_session = [&]() {
      while (message_queue_queue->peek()) {
        auto message_queue_opt = message_queue_queue->pop();
        TUPLE_3D_REF(socket_type, session_id, message_queue, *message_queue_opt);

        switch (socket_type) {
          case socket_e::video:
            if (message_queue) {
              peer_to_video_session.emplace(session_id, message_queue);
            } else {
              peer_to_video_session.erase(session_id);
            }
            break;
          case socket_e::audio:
            if (message_queue) {
              peer_to_audio_session.emplace(session_id, message_queue);
            } else {
              peer_to_audio_session.erase(session_id);
            }
            break;
        }
      }
    };

    auto recv_func_init = [&](udp::socket &sock, int buf_elem, std::map<av_session_id_t, message_queue_t> &peer_to_session) {
      recv_func[buf_elem] = [&, buf_elem](const boost::system::error_code &ec, size_t bytes) {
        auto fg = util::fail_guard([&]() {
          sock.async_receive_from(asio::buffer(buf[buf_elem]), peer, 0, recv_func[buf_elem]);
        });

        auto type_str = buf_elem ? "AUDIO"sv : "VIDEO"sv;
        BOOST_LOG(verbose) << "Recv: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;

        populate_peer_to_session();

        // No data, yet no error
        if (ec == boost::system::errc::connection_refused || ec == boost::system::errc::connection_reset) {
          return;
        }

        if (ec || !bytes) {
          BOOST_LOG(error) << "Couldn't receive data from udp socket: "sv << ec.message();
          return;
        }

        if (bytes == 4) {
          // For legacy PING packets, find the matching session by address.
          auto it = peer_to_session.find(peer.address());
          if (it != std::end(peer_to_session)) {
            BOOST_LOG(debug) << "RAISE: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;
            it->second->raise(peer, std::string {buf[buf_elem].data(), bytes});
          }
        } else if (bytes >= sizeof(SS_PING)) {
          auto ping = (PSS_PING) buf[buf_elem].data();

          // For new PING packets that include a client identifier, search by payload.
          auto it = peer_to_session.find(std::string {ping->payload, sizeof(ping->payload)});
          if (it != std::end(peer_to_session)) {
            BOOST_LOG(debug) << "RAISE: "sv << peer.address().to_string() << ':' << peer.port() << " :: " << type_str;
            it->second->raise(peer, std::string {buf[buf_elem].data(), bytes});
          }
        }
      };
    };

    recv_func_init(video_sock, 0, peer_to_video_session);
    recv_func_init(audio_sock, 1, peer_to_audio_session);

    video_sock.async_receive_from(asio::buffer(buf[0]), peer, 0, recv_func[0]);
    audio_sock.async_receive_from(asio::buffer(buf[1]), peer, 0, recv_func[1]);

    while (!broadcast_shutdown_event->peek()) {
      io.run();
    }
  }

  void videoBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto video_epoch = std::chrono::steady_clock::now();

    // Video traffic is sent on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    logging::min_max_avg_periodic_logger<double> frame_processing_latency_logger(debug, "Frame processing latency", "ms");

    logging::time_delta_periodic_logger frame_send_batch_latency_logger(debug, "Network: each send_batch() latency");
    logging::time_delta_periodic_logger frame_fec_latency_logger(debug, "Network: each FEC block latency");
    logging::time_delta_periodic_logger frame_network_latency_logger(debug, "Network: frame's overall network latency");

    crypto::aes_t iv(12);

    auto timer = platf::create_high_precision_timer();
    if (!timer || !*timer) {
      BOOST_LOG(error) << "Failed to create timer, aborting video broadcast thread";
      return;
    }

    auto ratecontrol_next_frame_start = std::chrono::steady_clock::now();
    // With wire pacing on, each session keeps its own schedule on this shared sender.
    stream_pacing::session_starts_t ratecontrol_session_starts;

    // Persistent reusable buffers — avoids per-frame heap allocation.
    // These grow to steady-state size within the first few frames and stay there.
    std::vector<uint8_t> replace_bufs[2];  // ping-pong for multiple replacements
    std::vector<uint8_t> concat_buf;

    while (auto packet = packets->pop()) {
      packet->trace_dequeued = packet->trace_packet != 0;
      const char *trace_disposition = "exception_before_send";
      std::uint64_t trace_send_calls = 0;
      bool trace_sequence_published = false;
      std::int64_t trace_initial_lowseq = -1, trace_published_lowseq = -1;
      const bool trace_missing_timestamp = !packet->frame_timestamp;
      auto trace_frame_end = util::fail_guard([&] {
        if (!vrr_trace::enabled()) return;
        vrr_trace::record(vrr_trace::event_t(trace_send_calls ? "send_frame_end" : "dequeued_not_sent")
          .u("packet", packet->trace_packet).s("reason", trace_disposition).u("send_api_calls", trace_send_calls)
          .u("lowseq_published", trace_sequence_published).i("initial_lowseq", trace_initial_lowseq).i("published_lowseq", trace_published_lowseq)
          .u("sequence_reuse_possible", trace_send_calls && !trace_sequence_published));
      });
      if (vrr_trace::enabled()) {
        auto event = vrr_trace::event_t("packet_dequeue").u("packet", packet->trace_packet)
        .u("encoder", packet->trace_encoder).u("submission", packet->trace_submission).i("frame_index", packet->frame_index())
        .o("frame_timestamp_ns", vrr_trace::ns(packet->frame_timestamp)).o("encode_done_ns", vrr_trace::ns(packet->encode_done_timestamp))
        .u("source_clock_timestamp", packet->source_clock_timestamp).u("source_time_paced", packet->source_time_paced);
        video::packet_trace_fields::append(event, packet->encoder_setting, packet->pyrowave_work_receipt);
        vrr_trace::record(event);
      }
      if (shutdown_event->peek()) {
        trace_disposition = "broadcast_shutdown";
        break;
      }

      frame_network_latency_logger.first_point_now();

      auto delivery = packet->channel_data.acquire();
      if (!delivery) {
        trace_disposition = "destination_unavailable";
        continue;
      }
      auto session = static_cast<session_t *>(delivery.get());
      // Frame-submission ledger (#611): this frame's identity and immutable encoder setting, recorded at
      // the acquired destination before any send. Its disposition comes only from the actual send API
      // return values below and is completed when this iteration ends, however it ends.
      stream_frame_feedback::frame_send_record_t submission_record {
        session->frame_submission_ledger.get(), packet->frame_index(), packet->encoder_setting};
      auto lowseq = session->video.lowseq;
      trace_initial_lowseq = trace_published_lowseq = lowseq;
      if (vrr_trace::enabled()) vrr_trace::record(vrr_trace::event_t("send_context").u("packet", packet->trace_packet)
        .u("session_generation", session->session_generation).i("initial_lowseq", lowseq).o("video_epoch_steady_ns", vrr_trace::ns(video_epoch)));
      std::optional<std::uint32_t> source_rtp_timestamp;
      if (packet->source_clock_timestamp) {
        if (!packet->frame_timestamp) {
          trace_disposition = "source_timestamp_unavailable";
          submission_record.not_sent();
          continue;
        }
        source_rtp_timestamp = vrr_pacing::rtp_timestamp(
          std::chrono::duration_cast<std::chrono::nanoseconds>(packet->frame_timestamp->time_since_epoch()).count(),
          std::chrono::duration_cast<std::chrono::nanoseconds>(video_epoch.time_since_epoch()).count());
        if (!source_rtp_timestamp) {
          trace_disposition = "source_rtp_unrepresentable";
          submission_record.not_sent();
          continue;
        }
      }

      std::string_view payload {(char *) packet->data(), packet->data_size()};

      // Feed raw encoded frame to the stream recorder (before any header modifications).
      // Path-agnostic (labwc / gamescope / portal): same post-encode tap.
      if (stream_recorder::is_recording() || stream_recorder::current_mode() == stream_recorder::mode_t::replay_buffer) {
        // Passive provenance (#359): the index and frame_timestamp exactly as they are here,
        // before the send path below may fill a missing timestamp. Evidence only, never PTS.
        stream_recorder::packet_provenance_t provenance;
        provenance.frame_index = packet->frame_index();
        provenance.frame_timestamp = packet->frame_timestamp;
        provenance.source_clock_timestamp = packet->source_clock_timestamp;
        provenance.source_time_paced = packet->source_time_paced;
        stream_recorder::push_video(
          packet->data(), packet->data_size(),
          packet->is_idr(),
          session->session_generation,
          session->config.monitor.videoFormat,
          provenance
        );
      }

      // Apply replacements on the packet payload before performing any other operations.
      // We need to know the final frame size to calculate the last packet size, and we
      // must avoid matching replacements against the frame header or any other non-video
      // part of the payload.
      if (packet->is_idr() && packet->replacements) {
        int replace_idx = 0;
        for (auto &replacement : *packet->replacements) {
          auto &buf = replace_bufs[replace_idx];
          replace_into(buf, payload, replacement.old, replacement._new);
          payload = {(char *) buf.data(), buf.size()};
          replace_idx ^= 1;  // alternate buffers to avoid source/dest overlap
        }
      }

      const auto encoded_frame_bytes = payload.size();

      video_short_frame_header_t frame_header = {};
      frame_header.headerType = 0x01;  // Short header type
      frame_header.frameType = packet->is_idr()                     ? 2 :
                               packet->after_ref_frame_invalidation ? 5 :
                                                                      1;
      frame_header.lastPayloadLen = (payload.size() + sizeof(frame_header)) % (session->config.packetsize - sizeof(NV_VIDEO_PACKET));
      if (frame_header.lastPayloadLen == 0) {
        frame_header.lastPayloadLen = session->config.packetsize - sizeof(NV_VIDEO_PACKET);
      }

      if (packet->frame_timestamp) {
        auto duration_to_latency = [](const std::chrono::steady_clock::duration &duration) {
          const auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
          return (uint16_t) std::clamp<decltype(duration_us)>((duration_us + 50) / 100, 0, std::numeric_limits<uint16_t>::max());
        };

        // T2: this is the send thread handing this packet off (the pacer
        // sleep, if any, already happened earlier in the loop that calls
        // this). Shared with the wire latency calc below so P0-3's
        // out-of-band histogram costs no extra steady_clock::now() call.
        auto t2_send_time = std::chrono::steady_clock::now();

        uint16_t latency = duration_to_latency(t2_send_time - *packet->frame_timestamp);
        frame_header.frame_processing_latency = latency;
        frame_processing_latency_logger.collect_and_log(latency / 10.);

        if (packet->encode_done_timestamp) {
          stream_stats::record_frame_timing(session->device_uuid, session->session_generation, *packet->frame_timestamp, *packet->encode_done_timestamp, t2_send_time);
          // P0-5 gate-authoritative run capture (measurement-spec-v1.md 6.4) -
          // independent of the rolling ring above; a no-op unless a benchmark
          // run is currently active/draining for this exact session.
          stream_stats::record_benchmark_sample(session->device_uuid, session->session_generation, *packet->frame_timestamp, *packet->encode_done_timestamp, t2_send_time);
        }
      } else {
        frame_header.frame_processing_latency = 0;
      }

      auto fecPercentage = config::stream.fec_percentage;

      // Insert space for packet headers
      auto blocksize = session->config.packetsize + MAX_RTP_HEADER_SIZE;
      auto payload_blocksize = blocksize - sizeof(video_packet_raw_t);
      concat_and_insert_into(concat_buf, sizeof(video_packet_raw_t), payload_blocksize, std::string_view {(char *) &frame_header, sizeof(frame_header)}, payload);

      payload = std::string_view {(char *) concat_buf.data(), concat_buf.size()};

      const auto fec_selection = adaptive_bitrate::frame_fec_selection(
        session->session_generation, packet->frame_index(), fecPercentage);
      const auto [configured_fec, adaptive_fec] = fec_selection.allocation;
      fecPercentage = configured_fec;
      // Applied pacing inverts the frame's encoder allocation in this domain;
      // the fit and oversized fallback below change only its packetization.
      const int allocation_fec_percentage = adaptive_fec;
      if (adaptive_fec != fecPercentage) {
        // Keep the established configured-envelope warning and fallback for
        // an enormous frame. A trial may step down for this frame, never strip
        // parity from one the configured percentage can protect.
        if (const auto fit = fit_frame_fec(payload.size(), blocksize, fecPercentage,
              adaptive_fec, session->config.minRequiredFecPackets)) {
          fecPercentage = fit->envelope_percentage;
        }
      }

      // The max number of data shards per block is found by solving this system of equations for D:
      // D = 255 - P
      // P = D * F
      // which results in the solution:
      // D = 255 / (1 + F)
      // multiplied by 100 since F is the percentage as an integer:
      // D = (255 * 100) / (100 + F)
      auto max_data_shards_per_fec_block = (RS8_DATA_SHARDS_MAX * 100) / (100 + fecPercentage);

      // Compute the number of FEC blocks needed for this frame using the block size and max shards
      auto max_data_per_fec_block = max_data_shards_per_fec_block * blocksize;
      auto fec_blocks_needed = (payload.size() + (max_data_per_fec_block - 1)) / max_data_per_fec_block;

      // If the number of FEC blocks needed exceeds the protocol limit, turn off FEC for this frame.
      // For normal FEC percentages, this should only happen for enormous frames (over 800 packets at 20%).
      if (fec_blocks_needed > MAX_VIDEO_FEC_BLOCKS) {
        const auto frame_type = packet->is_idr() ? fec_frame_type_e::idr :
                                packet->after_ref_frame_invalidation ? fec_frame_type_e::reference_invalidation :
                                                                       fec_frame_type_e::delta;
        const oversized_fec_frame_observation_t observation {
          .encoded_frame_bytes = encoded_frame_bytes,
          .packetized_frame_bytes = payload.size(),
          .protected_payload_limit_bytes = max_data_per_fec_block * MAX_VIDEO_FEC_BLOCKS,
          .required_blocks = fec_blocks_needed,
          .fec_percentage = fecPercentage,
          .packet_size = session->config.packetsize,
          .frame_type = frame_type
        };
        if (fecPercentage > 0) {
          stream_stats::record_oversized_fec_frame(
            session->session_generation,
            observation.encoded_frame_bytes,
            observation.packetized_frame_bytes,
            observation.protected_payload_limit_bytes,
            observation.required_blocks,
            observation.fec_percentage,
            observation.packet_size,
            fec_frame_type_name(observation.frame_type)
          );
          if (const auto summary = session->fec_warning_tracker.observe(observation)) {
            BOOST_LOG(warning)
              << "Skipping FEC for oversized encoded frame(s); frame data is still transmitted without parity "sv
              << "[frames_since_last_report="sv << summary->frame_count
              << ", encoded_bytes_max="sv << summary->largest_encoded_frame_bytes
              << ", packetized_bytes_max="sv << summary->largest_packetized_frame_bytes
              << ", protected_limit_bytes="sv << summary->protected_payload_limit_bytes
              << ", required_blocks_max="sv << summary->max_required_blocks
              << ", protocol_blocks_max="sv << MAX_VIDEO_FEC_BLOCKS
              << ", largest_frame_type="sv << fec_frame_type_name(summary->largest_frame_type)
              << ", idr_frames="sv << summary->idr_frame_count
              << ", reference_invalidation_frames="sv << summary->reference_invalidation_frame_count
              << ", fec_percentage="sv << summary->fec_percentage
              << ", packet_size="sv << summary->packet_size
              << ", stream="sv << session->config.monitor.width << 'x' << session->config.monitor.height
              << '@' << session->config.monitor.framerate
              << ", encoder_bitrate_kbps="sv << session->config.monitor.bitrate
              << "]. This is sender-side frame-size evidence, not proof of packet loss; "sv
              << "lower bitrate only if client media-loss or pacing telemetry also shows impact."sv;
          }
        }
        fecPercentage = 0;
        fec_blocks_needed = MAX_VIDEO_FEC_BLOCKS;
      }

      std::array<std::string_view, MAX_VIDEO_FEC_BLOCKS> fec_blocks;
      decltype(fec_blocks)::iterator
        fec_blocks_begin = std::begin(fec_blocks),
        fec_blocks_end = std::begin(fec_blocks) + fec_blocks_needed;

      BOOST_LOG(verbose) << "Generating "sv << fec_blocks_needed << " FEC blocks"sv;

      // Align individual FEC blocks to blocksize
      auto unaligned_size = payload.size() / fec_blocks_needed;
      auto aligned_size = ((unaligned_size + (blocksize - 1)) / blocksize) * blocksize;

      // If we exceed the 10-bit FEC packet index (which means our frame exceeded 4096 packets),
      // the frame will be unrecoverable. Log an error for this case.
      if (aligned_size / blocksize >= 1024) {
        BOOST_LOG(error) << "Encoder produced a frame too large to send! Is the encoder broken? (needed "sv << (aligned_size / blocksize) << " packets)"sv;
      }

      // Split the data into aligned FEC blocks
      for (int x = 0; x < fec_blocks_needed; ++x) {
        if (x == fec_blocks_needed - 1) {
          // The last block must extend to the end of the payload
          fec_blocks[x] = payload.substr(x * aligned_size);
        } else {
          // Earlier blocks just extend to the next block offset
          fec_blocks[x] = payload.substr(x * aligned_size, aligned_size);
        }
      }

      std::uint64_t generated_blocks = 0, generated_data_shards = 0, generated_parity_shards = 0;
      std::uint64_t generated_data_bytes = 0, generated_parity_bytes = 0;
      auto generated_fec_observation = util::fail_guard([&] {
        stream_stats::record_generated_fec(session->session_generation, generated_blocks,
          generated_data_shards, generated_parity_shards, generated_data_bytes, generated_parity_bytes);
      });

      try {
        // Use around 80% of 1Gbps, unless wire pacing paces this session at its own negotiated rate.
        auto pacing = stream_pacing::select_rate(config::stream.wire_pacing, session->config.bitrate_request.split_kbps,
          config::stream.wire_pacing_headroom, blocksize);
        bool refresh_applied_pacing = false;
        size_t ratecontrol_packets_in_1ms = pacing.packets_in_1ms;

        // Send less than 64K in a single batch.
        // On Windows, batches above 64K seem to bypass SO_SNDBUF regardless of its size,
        // appear in "Other I/O" and begin waiting for interrupts.
        // This gives inconsistent performance so we'd rather avoid it.
        size_t send_batch_size = 64 * 1024 / blocksize;
        // Also don't exceed 64 packets, which can happen when Moonlight requests
        // unusually small packet size.
        // Generic Segmentation Offload on Linux can't do more than 64.
        send_batch_size = std::min<size_t>(64, send_batch_size);
        const auto legacy_send_batch_size = send_batch_size;
        send_batch_size = stream_pacing::send_batch_limit(pacing, send_batch_size);

        // Don't ignore the last ratecontrol group of the previous frame
        auto ratecontrol_frame_start = pacing.enabled ?
          ratecontrol_session_starts.frame_start(session->session_generation, std::chrono::steady_clock::now()) :
          std::max(ratecontrol_next_frame_start, std::chrono::steady_clock::now());

        size_t ratecontrol_frame_packets_sent = 0;
        size_t ratecontrol_group_packets_sent = 0;

        auto blockIndex = 0;
        std::for_each(fec_blocks_begin, fec_blocks_end, [&](std::string_view &current_payload) {
          if (delivery.cancelled()) { trace_disposition = "cancelled"; return; }
          auto packets = (current_payload.size() + (blocksize - 1)) / blocksize;

          for (int x = 0; x < packets; ++x) {
            auto *inspect = (video_packet_raw_t *) &current_payload[x * blocksize];

            inspect->packet.frameIndex = packet->frame_index();
            inspect->packet.streamPacketIndex = ((uint32_t) lowseq + x) << 8;

            // Match multiFecFlags with Moonlight
            inspect->packet.multiFecFlags = 0x10;
            inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);

            inspect->packet.flags = FLAG_CONTAINS_PIC_DATA;
            if (x == 0) {
              inspect->packet.flags |= FLAG_SOF;
            }
            if (x == packets - 1) {
              inspect->packet.flags |= FLAG_EOF;
            }
          }

          frame_fec_latency_logger.first_point_now();
          // If video encryption is enabled, we allocate space for the encryption header before each shard
          auto shards = fec::encode(current_payload, blocksize, fecPercentage, session->config.minRequiredFecPackets, session->video.cipher ? sizeof(video_packet_enc_prefix_t) : 0);
          ++generated_blocks;
          generated_data_shards += shards.data_shards;
          generated_parity_shards += shards.size() - shards.data_shards;
          generated_data_bytes += shards.data_shards * (shards.blocksize + shards.prefixsize);
          generated_parity_bytes += (shards.size() - shards.data_shards) * (shards.blocksize + shards.prefixsize);
          frame_fec_latency_logger.second_point_now_and_log();

          const auto select_applied_pacing = [&] {
            return stream_applied_pacing::select_rate(config::stream.wire_pacing, session->config.bitrate_request,
              config::stream.wire_pacing_headroom, shards.blocksize, shards.prefixsize,
              session->session_generation, packet->frame_index(), packet->encoder_setting ? &*packet->encoder_setting : nullptr,
              config::stream.wire_pacing && packet->encoder_setting ?
                adaptive_bitrate::get_live_pacing_cap(session->session_generation) : std::nullopt,
              allocation_fec_percentage);
          };
          if (blockIndex == 0) {
            const auto selected = select_applied_pacing();
            pacing = selected.rate;
            refresh_applied_pacing = selected.refreshable();
          }
          const auto refresh_pacing = [&] {
            if (refresh_applied_pacing) stream_applied_pacing::tighten(pacing, select_applied_pacing());
            ratecontrol_packets_in_1ms = pacing.packets_in_1ms;
            send_batch_size = stream_pacing::send_batch_limit(pacing, legacy_send_batch_size);
          };
          refresh_pacing();
          if (blockIndex == 0 && vrr_trace::enabled()) {
            auto event = vrr_trace::event_t("send_constants").u("packet", packet->trace_packet)
              .u("batch_size", send_batch_size).u("blocksize", blocksize).u("packets_per_1ms", ratecontrol_packets_in_1ms)
              .u("fec_blocks", fec_blocks_needed).i("fec_percentage", fecPercentage)
              .s("pacing", stream_pacing::rate_name(pacing)).u("packets_per_second", pacing.packets_per_second)
              .s("fec_selection_basis", live_tuning_fec::selection_basis_name(fec_selection.basis));
            // Selection is frozen before fitting/constructing this frame's FEC.
            // An unavailable scope must not borrow the session or latest request.
            if (fec_selection.generation) {
              event.u("fec_selection_generation", *fec_selection.generation)
                .i("fec_configured_percentage", configured_fec).i("fec_nominal_percentage", adaptive_fec);
            } else {
              event.n("fec_selection_generation").n("fec_configured_percentage").n("fec_nominal_percentage");
            }
            if (fec_selection.authority_revision) {
              event.u("fec_selection_authority_revision", *fec_selection.authority_revision);
            } else {
              event.n("fec_selection_authority_revision");
            }
            event.o("fec_selection_from_frame", fec_selection.from_frame);
            vrr_trace::record(event);
          }

          auto peer_address = session->video.peer.address();
          auto batch_info = platf::batched_send_info_t {
            shards.headers.begin(),
            shards.prefixsize,
            shards.payload_buffers,
            shards.blocksize,
            0,
            0,
            (uintptr_t) sock.native_handle(),
            peer_address,
            session->video.peer.port(),
            session->localAddress,
            delivery.cancellation(),
          };

          size_t next_shard_to_send = 0;

          // RTP video timestamps use a 90 KHz clock and the frame_timestamp from when the frame was captured
          // When a timestamp isn't available (duplicate frames), the timestamp from rate control is used instead.
          bool frame_is_dupe = false;
          if (!packet->frame_timestamp) {
            // With wire pacing on, from this session's own schedule.
            packet->frame_timestamp = pacing.enabled ?
              ratecontrol_session_starts.next(session->session_generation).value_or(ratecontrol_frame_start) :
              ratecontrol_next_frame_start;
            frame_is_dupe = true;
          }
          using rtp_tick = std::chrono::duration<uint32_t, std::ratio<1, 90000>>;
          uint32_t timestamp = source_rtp_timestamp ? *source_rtp_timestamp :
            std::chrono::round<rtp_tick>(*packet->frame_timestamp - video_epoch).count();
          if (vrr_trace::enabled()) vrr_trace::record(vrr_trace::event_t("rtp_block").u("packet", packet->trace_packet)
            .i("frame_index", packet->frame_index()).i("block", blockIndex).u("rtp_timestamp", timestamp)
            .u("timestamp_substituted", trace_missing_timestamp).o("effective_frame_timestamp_ns", vrr_trace::ns(packet->frame_timestamp))
            .o("video_epoch_steady_ns", vrr_trace::ns(video_epoch)).i("first_lowseq", lowseq).u("shards", shards.size())
            .u("data_shards", shards.data_shards).u("source_rtp_mapping", !!source_rtp_timestamp));

          // set FEC info now that we know for sure what our percentage will be for this frame
          for (auto x = 0; x < shards.size(); ++x) {
            if (delivery.cancelled()) { trace_disposition = "cancelled"; return; }
            auto *inspect = (video_packet_raw_t *) shards.data(x);

            inspect->packet.fecInfo =
              (x << 12 |
               shards.data_shards << 22 |
               shards.percentage << 4);

            inspect->rtp.header = 0x80 | FLAG_EXTENSION;
            inspect->rtp.sequenceNumber = util::endian::big<uint16_t>(lowseq + x);
            inspect->rtp.timestamp = util::endian::big<uint32_t>(timestamp);

            inspect->packet.multiFecBlocks = (blockIndex << 4) | ((fec_blocks_needed - 1) << 6);
            inspect->packet.frameIndex = packet->frame_index();

            // Encrypt this shard if video encryption is enabled
            if (session->video.cipher) {
              // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
              // Section 8.2.1. The sequence number is our "invocation" field and the 'V' in the
              // high bytes is the "fixed" field. Because each client provides their own unique
              // key, our values in the fixed field need only uniquely identify each independent
              // use of the client's key with AES-GCM in our code.
              //
              // The IV counter is 64 bits long which allows for 2^64 encrypted video packets
              // to be sent to each client before the IV repeats.
              std::copy_n((uint8_t *) &session->video.gcm_iv_counter, sizeof(session->video.gcm_iv_counter), std::begin(iv));
              iv[11] = 'V';  // Video stream
              session->video.gcm_iv_counter++;

              // Encrypt the target buffer in place
              auto *prefix = (video_packet_enc_prefix_t *) shards.prefix(x);
              prefix->frameNumber = packet->frame_index();
              std::copy(std::begin(iv), std::end(iv), prefix->iv);
              session->video.cipher->encrypt(std::string_view {(char *) inspect, (size_t) blocksize}, prefix->tag, (uint8_t *) inspect, &iv);
            }

            if (x - next_shard_to_send + 1 >= send_batch_size ||
                x + 1 == shards.size()) {
              // A lower cap can split the prepared range into smaller batches.
              // Every actual shard (data, padded tail or parity) is charged once
              // at its constructed block+prefix size, including across blocks.
              while (next_shard_to_send <= x) {
                refresh_pacing();
                // Do pacing within the frame.
                // Also trigger pacing before the first send_batch() of the frame
                // to account for the last send_batch() of the previous frame.
                if (ratecontrol_group_packets_sent >= ratecontrol_packets_in_1ms ||
                    ratecontrol_frame_packets_sent == 0) {
                  auto due = ratecontrol_frame_start + stream_pacing::send_offset(pacing, ratecontrol_frame_packets_sent);

                  auto now = std::chrono::steady_clock::now();
                  while (now < due) {
                    if (delivery.cancelled()) { trace_disposition = "cancelled"; return; }
                    refresh_pacing();
                    due = ratecontrol_frame_start + stream_pacing::send_offset(pacing, ratecontrol_frame_packets_sent);
                    // Wire pacing sleeps to an absolute deadline, and keeps the timer where it cannot.
                    if (!pacing.enabled || !stream_pacing::sleep_until(stream_pacing::next_wake(due, now))) {
                      timer->sleep_for(std::min(std::chrono::duration_cast<std::chrono::nanoseconds>(due - now),
                        std::chrono::duration_cast<std::chrono::nanoseconds>(10ms)));
                    }
                    now = std::chrono::steady_clock::now();
                  }

                  ratecontrol_group_packets_sent = 0;
                }

                size_t current_batch_size = std::min<size_t>(x - next_shard_to_send + 1, send_batch_size);
                batch_info.block_offset = next_shard_to_send;
                batch_info.block_count = current_batch_size;

                frame_send_batch_latency_logger.first_point_now();
                // Use a batched send if it's supported on this platform
                vrr_trace::send_attempt_t trace_batch {packet->trace_packet, blockIndex,
                  static_cast<std::int64_t>(lowseq) + static_cast<std::int64_t>(next_shard_to_send), current_batch_size, "send_batch"};
                ++trace_send_calls;
                const auto reception_begin = session->native_reception ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
                const bool batch_result = platf::send_batch(batch_info);
                const auto reception_end = session->native_reception ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
                if (session->native_reception) {
                  for (size_t n = 0; n < current_batch_size; ++n) {
                    const auto shard = next_shard_to_send + n;
                    session->native_reception->record(packet->frame_index(), static_cast<std::uint16_t>(lowseq + shard),
                      static_cast<std::uint32_t>(shards.blocksize + shards.prefixsize), shard >= shards.data_shards,
                      reception_begin, reception_end, batch_result);
                  }
                }
                submission_record.send_returned(true, batch_result);
                trace_batch.finish(batch_result);
                if (!batch_result) {
                  if (delivery.cancelled()) { trace_disposition = "cancelled_after_batch"; return; }
                  if (vrr_trace::enabled()) vrr_trace::record(vrr_trace::event_t("whole_range_fallback").u("packet", packet->trace_packet)
                    .u("retry_of", trace_batch.id()).i("first_lowseq", static_cast<std::int64_t>(lowseq) + static_cast<std::int64_t>(next_shard_to_send))
                    .u("count", current_batch_size).u("duplicate_possible", 1).n("batch_accepted_count"));
                  // Batched send is not available, so send each packet individually
                  BOOST_LOG(verbose) << "Falling back to unbatched send"sv;
                  for (auto y = 0; y < current_batch_size; y++) {
                    if (delivery.cancelled()) { trace_disposition = "cancelled_during_fallback"; return; }
                    auto send_info = platf::send_info_t {
                      shards.prefix(next_shard_to_send + y),
                      shards.prefixsize,
                      shards.data(next_shard_to_send + y),
                      shards.blocksize,
                      (uintptr_t) sock.native_handle(),
                      peer_address,
                      session->video.peer.port(),
                      session->localAddress,
                      delivery.cancellation(),
                    };

                    vrr_trace::send_attempt_t trace_single {packet->trace_packet, blockIndex,
                      static_cast<std::int64_t>(lowseq) + static_cast<std::int64_t>(next_shard_to_send) + y, 1, "send", trace_batch.id()};
                    ++trace_send_calls;
                    const auto reception_single_begin = session->native_reception ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
                    const bool single_result = platf::send(send_info);
                    const auto reception_single_end = session->native_reception ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
                    if (session->native_reception) {
                      const auto shard = next_shard_to_send + y;
                      session->native_reception->record(packet->frame_index(), static_cast<std::uint16_t>(lowseq + shard),
                        static_cast<std::uint32_t>(shards.blocksize + shards.prefixsize), shard >= shards.data_shards,
                        reception_single_begin, reception_single_end, single_result);
                    }
                    submission_record.send_returned(false, single_result);
                    trace_single.finish(single_result);
                  }
                }
                frame_send_batch_latency_logger.second_point_now_and_log();

                ratecontrol_group_packets_sent += current_batch_size;
                ratecontrol_frame_packets_sent += current_batch_size;
                next_shard_to_send += current_batch_size;
              }
            }
          }

          // remember this in case the next frame comes immediately
          ratecontrol_next_frame_start = ratecontrol_frame_start + stream_pacing::send_offset(pacing, ratecontrol_frame_packets_sent);
          if (pacing.enabled) {
            ratecontrol_session_starts.frame_end(session->session_generation, ratecontrol_next_frame_start);
          }

          frame_network_latency_logger.second_point_now_and_log();

          BOOST_LOG(verbose) << "Sent Frame seq ["sv << packet->frame_index() << "] pts ["sv << timestamp
                             << "] shards ["sv << shards.size() << "/"sv << shards.percentage << "%]"sv
                             << (frame_is_dupe ? " Dupe" : "")
                             << (packet->is_idr() ? " Key" : "")
                             << (packet->after_ref_frame_invalidation ? " RFI" : "");

          ++blockIndex;
          lowseq += shards.size();
        });

        session->video.lowseq = lowseq;
        trace_sequence_published = true;
        trace_published_lowseq = lowseq;
        // Retirement is sticky, so any cancelled return above is still visible here.
        submission_record.path_finished(delivery.cancelled());
        note_sent_frame(*session, *packet, submission_record.disposition());
        if (!delivery.cancelled()) trace_disposition = "send_loop_returned_lowseq_published";
      } catch (const std::exception &e) {
        submission_record.exception();
        trace_disposition = "exception_before_lowseq_publication";
        BOOST_LOG(error) << "Broadcast video failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
      }
    }

    shutdown_event->raise(true);
  }

  void audioBroadcastThread(udp::socket &sock) {
    auto shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);
    auto packets = mail::man->queue<audio::packet_t>(mail::audio_packets);

    audio_packet_t audio_packet;
    fec::rs_t rs {reed_solomon_new(RTPA_DATA_SHARDS, RTPA_FEC_SHARDS)};
    crypto::aes_t iv(16);

    // For unknown reasons, the RS parity matrix computed by our RS implementation
    // doesn't match the one Nvidia uses for audio data. I'm not exactly sure why,
    // but we can simply replace it with the matrix generated by OpenFEC which
    // works correctly. This is possible because the data and FEC shard count is
    // constant and known in advance.
    const unsigned char parity[] = {0x77, 0x40, 0x38, 0x0e, 0xc7, 0xa7, 0x0d, 0x6c};
    memcpy(rs.get()->p, parity, sizeof(parity));

    audio_packet.rtp.header = 0x80;
    audio_packet.rtp.packetType = 97;
    audio_packet.rtp.ssrc = 0;

    // Audio traffic is sent on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    while (auto packet = packets->pop()) {
      if (shutdown_event->peek()) {
        break;
      }

      TUPLE_2D_REF(channel_data, packet_data, *packet);
      auto delivery = channel_data.acquire();
      if (!delivery) {
        continue;
      }
      auto session = static_cast<session_t *>(delivery.get());

      auto sequenceNumber = session->audio.sequenceNumber;
      auto timestamp = session->audio.timestamp;

      *(std::uint32_t *) iv.data() = util::endian::big<std::uint32_t>(session->audio.avRiKeyId + sequenceNumber);

      auto &shards_p = session->audio.shards_p;

      auto bytes = encode_audio(session->config.encryptionFlagsEnabled & SS_ENC_AUDIO, packet_data, shards_p[sequenceNumber % RTPA_DATA_SHARDS], iv, session->audio.cipher);
      if (bytes < 0) {
        BOOST_LOG(error) << "Couldn't encode audio packet"sv;
        break;
      }

      BOOST_LOG(verbose) << "Audio [seq "sv << sequenceNumber << ", pts "sv << timestamp << "] ::  send..."sv;

      audio_packet.rtp.sequenceNumber = util::endian::big(sequenceNumber);
      audio_packet.rtp.timestamp = util::endian::big(timestamp);

      session->audio.sequenceNumber++;
      session->audio.timestamp += session->config.audio.packetDuration;

      auto peer_address = session->audio.peer.address();
      try {
        auto send_info = platf::send_info_t {
          (const char *) &audio_packet,
          sizeof(audio_packet),
          (const char *) shards_p[sequenceNumber % RTPA_DATA_SHARDS],
          (size_t) bytes,
          (uintptr_t) sock.native_handle(),
          peer_address,
          session->audio.peer.port(),
          session->localAddress,
          delivery.cancellation(),
        };
        platf::send(send_info);
        if (delivery.cancelled()) continue;

        auto &fec_packet = session->audio.fec_packet;
        // initialize the FEC header at the beginning of the FEC block
        if (sequenceNumber % RTPA_DATA_SHARDS == 0) {
          fec_packet.fecHeader.baseSequenceNumber = util::endian::big(sequenceNumber);
          fec_packet.fecHeader.baseTimestamp = util::endian::big(timestamp);
        }

        // generate parity shards at the end of the FEC block
        if ((sequenceNumber + 1) % RTPA_DATA_SHARDS == 0) {
          reed_solomon_encode(rs.get(), shards_p.begin(), RTPA_TOTAL_SHARDS, bytes);

          for (auto x = 0; x < RTPA_FEC_SHARDS; ++x) {
            if (delivery.cancelled()) break;
            fec_packet.rtp.sequenceNumber = util::endian::big<std::uint16_t>(sequenceNumber + x + 1);
            fec_packet.fecHeader.fecShardIndex = x;

            auto send_info = platf::send_info_t {
              (const char *) &fec_packet,
              sizeof(fec_packet),
              (const char *) shards_p[RTPA_DATA_SHARDS + x],
              (size_t) bytes,
              (uintptr_t) sock.native_handle(),
              peer_address,
              session->audio.peer.port(),
              session->localAddress,
              delivery.cancellation(),
            };
            platf::send(send_info);
            BOOST_LOG(verbose) << "Audio FEC ["sv << (sequenceNumber & ~(RTPA_DATA_SHARDS - 1)) << ' ' << x << "] ::  send..."sv;
          }
        }
      } catch (const std::exception &e) {
        BOOST_LOG(error) << "Broadcast audio failed "sv << e.what();
        std::this_thread::sleep_for(100ms);
      }
    }

    shutdown_event->raise(true);
  }

  int start_broadcast(broadcast_ctx_t &ctx) {
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);
    auto protocol = address_family == net::IPV4 ? udp::v4() : udp::v6();
    auto control_port = net::map_port(CONTROL_PORT);
    auto video_port = net::map_port(VIDEO_STREAM_PORT);
    auto audio_port = net::map_port(AUDIO_STREAM_PORT);

    if (ctx.control_server.bind(address_family, control_port)) {
      BOOST_LOG(error) << "Couldn't bind Control server to port ["sv << control_port << "], likely another process already bound to the port"sv;

      return -1;
    }

    boost::system::error_code ec;
    ctx.video_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Video server: "sv << ec.message();

      return -1;
    }

    // Native send calls must never block before they can observe retirement.
    ctx.video_sock.native_non_blocking(true, ec);
    if (ec) {
      BOOST_LOG(error) << "Could not make the video socket nonblocking: " << ec.message();
      return -1;
    }

    // Set video socket send buffer size (SO_SENDBUF) to 1MB
    try {
      ctx.video_sock.set_option(boost::asio::socket_base::send_buffer_size(1024 * 1024));
    } catch (...) {
      BOOST_LOG(error) << "Failed to set video socket send buffer size (SO_SENDBUF)";
    }

    ctx.video_sock.bind(udp::endpoint(protocol, video_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Video server to port ["sv << video_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.audio_sock.open(protocol, ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't open socket for Audio server: "sv << ec.message();

      return -1;
    }

    // Native send calls must never block before they can observe retirement.
    ctx.audio_sock.native_non_blocking(true, ec);
    if (ec) {
      BOOST_LOG(error) << "Could not make the audio socket nonblocking: " << ec.message();
      return -1;
    }

    // Set audio socket send buffer size (SO_SENDBUF) to 512KB
    try {
      ctx.audio_sock.set_option(boost::asio::socket_base::send_buffer_size(512 * 1024));
    } catch (...) {
      BOOST_LOG(error) << "Failed to set audio socket send buffer size (SO_SENDBUF)";
    }

    ctx.audio_sock.bind(udp::endpoint(protocol, audio_port), ec);
    if (ec) {
      BOOST_LOG(fatal) << "Couldn't bind Audio server to port ["sv << audio_port << "]: "sv << ec.message();

      return -1;
    }

    ctx.message_queue_queue = std::make_shared<message_queue_queue_t::element_type>(30);

    ctx.video_thread = std::thread {videoBroadcastThread, std::ref(ctx.video_sock)};
    ctx.audio_thread = std::thread {audioBroadcastThread, std::ref(ctx.audio_sock)};
    ctx.control_thread = std::thread {controlBroadcastThread, &ctx.control_server};

    ctx.recv_thread = std::thread {recvThread, std::ref(ctx)};

    return 0;
  }

  void end_broadcast(broadcast_ctx_t &ctx) {
    auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

    broadcast_shutdown_event->raise(true);

    auto video_packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto audio_packets = mail::man->queue<audio::packet_t>(mail::audio_packets);

    // Minimize delay stopping video/audio threads
    video_packets->stop();
    audio_packets->stop();

    ctx.message_queue_queue->stop();
    ctx.io_context.stop();

    ctx.video_sock.close();
    ctx.audio_sock.close();

    video_packets.reset();
    audio_packets.reset();

    BOOST_LOG(debug) << "Waiting for main listening thread to end..."sv;
    ctx.recv_thread.join();
    BOOST_LOG(debug) << "Waiting for main video thread to end..."sv;
    ctx.video_thread.join();
    BOOST_LOG(debug) << "Waiting for main audio thread to end..."sv;
    ctx.audio_thread.join();
    BOOST_LOG(debug) << "Waiting for main control thread to end..."sv;
    ctx.control_thread.join();
    BOOST_LOG(debug) << "All broadcasting threads ended"sv;

    broadcast_shutdown_event->reset();
  }

  /// How long the wait for a first ping blocks before it looks again at whether the host is ending the session.
  constexpr std::chrono::milliseconds k_first_ping_stop_check {100};

  int await_first_ping(session_t *session, const message_queue_t &messages, socket_e type, std::string_view expected_payload, udp::endpoint &peer);

  int recv_ping(session_t *session, decltype(broadcast)::ptr_t ref, socket_e type, std::string_view expected_payload, udp::endpoint &peer, std::chrono::milliseconds timeout) {
    auto messages = std::make_shared<message_queue_t::element_type>(30);
    av_session_id_t session_id = std::string {expected_payload};

    // Only allow matches on the peer address for legacy clients
    if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1)) {
      ref->message_queue_queue->raise(type, peer.address(), messages);
    }
    ref->message_queue_queue->raise(type, session_id, messages);

    auto fg = util::fail_guard([&]() {
      messages->stop();

      // remove message queue from session
      if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1)) {
        ref->message_queue_queue->raise(type, peer.address(), nullptr);
      }
      ref->message_queue_queue->raise(type, session_id, nullptr);
    });

    return await_first_ping(session, messages, type, expected_payload, peer);
  }

  /**
   * Wait out ping_timeout for a socket's first ping, a slice at a time, and stop as soon as the host has
   * asked the session to end. The host ends a session it is still starting when the app it launched exits
   * at once; the wait used to sit out the whole timeout and then log a ping timeout that blamed the network.
   * A client that leaves during setup stops the session without that request, and keeps its own report.
   */
  int await_first_ping(session_t *session, const message_queue_t &messages, socket_e type, std::string_view expected_payload, udp::endpoint &peer) {
    const std::string_view socket_name = type == socket_e::video ? "video"sv : "audio"sv;
    const auto host_ending = [session]() {
      return session->graceful_stop_requested.load(std::memory_order_acquire);
    };
    const auto ended_by_host = [&]() {
      if (!session->start_watch.timeout_reported.exchange(true)) {
        BOOST_LOG(info) << "The host ended the stream for ["sv << session->device_name << "] before the client's first "sv
                        << socket_name << " ping arrived"sv;
      } else {
        BOOST_LOG(debug) << "No "sv << socket_name << " ping either; the host had already ended the stream"sv;
      }
      return -1;
    };

    auto start_time = std::chrono::steady_clock::now();
    auto current_time = start_time;

    while (current_time - start_time < config::stream.ping_timeout) {
      if (host_ending()) {
        return ended_by_host();
      }
      auto delta_time = current_time - start_time;

      auto msg_opt = messages->pop(std::min<std::chrono::steady_clock::duration>(k_first_ping_stop_check, config::stream.ping_timeout - delta_time));
      if (!msg_opt) {
        if (!messages->running()) {
          break;
        }
        current_time = std::chrono::steady_clock::now();
        continue;
      }

      TUPLE_2D_REF(recv_peer, msg, *msg_opt);
      if (msg.find(expected_payload) != std::string::npos) {
        // Match the new PING payload format
        BOOST_LOG(debug) << "Received ping [v2] from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
      } else if (!(session->config.mlFeatureFlags & ML_FF_SESSION_ID_V1) && msg == "PING"sv) {
        // Match the legacy fixed PING payload only if the new type is not supported
        BOOST_LOG(debug) << "Received ping [v1] from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
      } else {
        BOOST_LOG(debug) << "Received non-ping from "sv << recv_peer.address() << ':' << recv_peer.port() << " ["sv << util::hex_vec(msg) << ']';
        current_time = std::chrono::steady_clock::now();
        continue;
      }

      // Update connection details.
      peer = recv_peer;
      if (!session->start_watch.pinged.exchange(true)) {
        stream_stats::record_start_outcome(session->session_generation, stream_start::k_started);
      }
      return 0;
    }

    if (host_ending()) {
      return ended_by_host();
    }
    // Both sockets wait out the same timeout, so a client that left during its own setup would log
    // two ping timeouts that read as a network fault. That start is named once instead, and a client
    // that stayed, left only after waiting for video, or never connected still gets a real ping
    // timeout for each socket that heard nothing.
    const auto timeline = start_timeline(*session);
    const auto outcome = stream_start::classify_ping_timeout(timeline);
    const bool first_timeout = !session->start_watch.timeout_reported.exchange(true);
    if (outcome == stream_start::k_client_left_during_setup) {
      if (first_timeout) {
        BOOST_LOG(warning) << stream_start::client_left_during_setup_message(
          session->device_name, session_codec_name(*session), timeline.connected_for
        );
      } else {
        BOOST_LOG(debug) << "No "sv << socket_name << " ping either; the failed start is already reported"sv;
      }
    } else {
      const auto port = net::map_port(type == socket_e::video ? VIDEO_STREAM_PORT : AUDIO_STREAM_PORT);
      BOOST_LOG(error) << stream_start::ping_timeout_message(socket_name, port, config::stream.ping_timeout, timeline);
    }
    if (first_timeout) {
      stream_stats::record_start_outcome(
        session->session_generation,
        outcome,
        timeline.disconnected ? timeline.connected_for.count() : -1
      );
    }
    return -1;
  }

#ifdef __linux__
  /**
   * Carry this session's worker media instead of capturing the host.
   *
   * The worker encodes for exactly this client, so its frames enter the same
   * queues the host's own encoder feeds, stamped with this stream's packet
   * destination. From there the ordinary broadcast path does the rest: one
   * routing rule, one place that owns delivery. Every way this ends, ends the
   * stream, because a worker session has no host capture to fall back to.
   */
  void worker_media_thread(session_t *session) {
    const auto connection =
      session->worker_connection->connection->stream_connection(session->session_generation);
    auto video_packets = mail::man->queue<video::packet_t>(mail::video_packets);
    auto audio_packets = mail::man->queue<audio::packet_t>(mail::audio_packets);
    const auto destination = session->packet_owner.destination();
    auto shutdown_event = session->mail->event<bool>(mail::shutdown);
    auto idr_events = session->mail->event<bool>(mail::idr);
    auto invalidate_events =
      session->mail->event<std::pair<std::int64_t, std::int64_t>>(mail::invalidate_ref_frames);
    std::uint64_t dropped_before_audio_peer = 0;

    const multiseat::media::delivery_sinks_t sinks {
      .video = [&](std::vector<std::uint8_t> &&bytes, const std::int64_t index, const bool idr) {
        auto packet = std::make_unique<video::packet_raw_generic>(std::move(bytes), index, idr);
        packet->channel_data = destination;
        video_packets->raise(std::move(packet));
      },
      .audio = [&](std::vector<std::uint8_t> &&bytes) {
        // An audio frame that predates the client's audio socket has nowhere
        // to go, and the host's own capture has the same shape: it starts only
        // after that socket's ping. Dropping the first few is what that costs.
        if (!session->audio_peer_known.load(std::memory_order_acquire)) {
          ++dropped_before_audio_peer;
          return;
        }
        audio::buffer_t buffer {bytes.size()};
        std::copy(bytes.begin(), bytes.end(), std::begin(buffer));
        audio_packets->raise(destination, std::move(buffer));
      },
      .bitrate_clamped = [](std::uint32_t requested, std::uint32_t selected, std::uint32_t ceiling) {
        // A normal worker limit is useful information while the stream starts,
        // not a warning about stream health or a teardown-only summary.
        BOOST_LOG(info) << multiseat::media::bitrate_clamp_message(requested, selected, ceiling);
      },
    };
    const multiseat::media::host_requests_t requests {
      .stop_requested = [&] {
        return !shutdown_event->running() || shutdown_event->peek();
      },
      .take_idr_request = [&] {
        return static_cast<bool>(idr_events->try_pop());
      },
      .take_invalidation = [&]() -> std::optional<std::pair<std::int64_t, std::int64_t>> {
        if (auto range = invalidate_events->try_pop()) {
          return *range;
        }
        return {};
      },
    };
    const multiseat::media::expected_media_t expected {
      .width = static_cast<std::uint16_t>(session->config.monitor.width),
      .height = static_cast<std::uint16_t>(session->config.monitor.height),
      .fps = static_cast<std::uint32_t>(session->config.monitor.framerate),
      .video_format = session->config.monitor.videoFormat,
      .audio_channels = static_cast<std::uint8_t>(session->config.audio.channels),
      .bitrate_kbps = static_cast<std::uint32_t>(std::max(1, session->config.monitor.bitrate)),
    };

    BOOST_LOG(info) << "Carrying worker media for this session"sv;
    const auto report = multiseat::media::run(connection, expected, sinks, requests);
    const auto summary = [&] {
      return std::string {multiseat::media::describe(report.status)} +
             (report.detail.empty() ? std::string {} : " ("s + report.detail + ")"s) +
             ": "s + std::to_string(report.selected_bitrate_kbps) + " kbps video target, "s +
             std::to_string(report.video_frames) + " video frames, "s +
             std::to_string(report.keyframes) + " keyframes, "s +
             std::to_string(report.audio_frames) + " audio frames, "s +
             std::to_string(report.discontinuities) + " discontinuities, "s +
             std::to_string(report.idr_requests) + " keyframe requests"s +
             (dropped_before_audio_peer == 0 ? std::string {} :
                ", "s + std::to_string(dropped_before_audio_peer) +
                  " audio frames dropped before the client's audio socket answered"s);
    };
    if (multiseat::media::ended_cleanly(report.status)) {
      BOOST_LOG(info) << "Worker media ended: "sv << summary();
    } else {
      BOOST_LOG(error) << "Worker media failed: "sv << summary();
    }
  }
#endif

  void videoThread(session_t *session) {
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    while_starting_do_nothing(session->state);

    auto ref = broadcast.ref();
    auto error = recv_ping(session, ref, socket_e::video, session->video.ping_payload, session->video.peer, config::stream.ping_timeout);
    if (error < 0) {
      return;
    }

    // Enable local prioritization and QoS tagging on video traffic if requested by the client
    auto address = session->video.peer.address();
    session->video.qos = platf::enable_socket_qos(ref->video_sock.native_handle(), address, session->video.peer.port(), platf::qos_data_type_e::video, session->config.videoQosType != 0);

#ifdef __linux__
    if (session->worker_connection) {
      worker_media_thread(session);
      return;
    }
#endif
    BOOST_LOG(debug) << "Start capturing Video"sv;
    video::capture(session->mail, session->config.monitor, session->packet_owner.destination());
  }

  void audioThread(session_t *session) {
    auto fg = util::fail_guard([&]() {
      session::stop(*session);
    });

    while_starting_do_nothing(session->state);

    auto ref = broadcast.ref();
    auto error = recv_ping(session, ref, socket_e::audio, session->audio.ping_payload, session->audio.peer, config::stream.ping_timeout);
    if (error < 0) {
      return;
    }

    // Enable local prioritization and QoS tagging on audio traffic if requested by the client
    auto address = session->audio.peer.address();
    session->audio.qos = platf::enable_socket_qos(ref->audio_sock.native_handle(), address, session->audio.peer.port(), platf::qos_data_type_e::audio, session->config.audioQosType != 0);

#ifdef __linux__
    session->audio_peer_known.store(true, std::memory_order_release);
    if (session->worker_connection) {
      // One worker channel carries both, and the video thread reads it. This
      // thread still owns the audio socket's ping and QoS, so it stays for the
      // life of the session rather than ending it by returning.
      session->mail->event<bool>(mail::shutdown)->view();
      return;
    }
#endif
    BOOST_LOG(debug) << "Start capturing Audio"sv;
    audio::capture(session->mail, session->config.audio, session->packet_owner.destination());
  }

  namespace session {
    std::atomic_uint running_sessions;
    std::atomic_uint running_host_sessions;
    // The last old generation must finish retiring its Doctor scope and
    // clearing per-stream evidence before the first new generation can become
    // Auto-Fix eligible. Without one boundary lock, concurrent RTSP cleanup
    // and reconnect can briefly expose old loss as current evidence.
    std::mutex stream_generation_boundary_mutex;

    // Source of session_t::session_generation. Starts at 1 so 0 stays
    // available as an obviously-invalid/unset sentinel.
    std::atomic<std::uint64_t> next_session_generation {1};

    unsigned active_count() {
      return running_sessions.load(std::memory_order_relaxed);
    }

    unsigned active_host_count() {
      return running_host_sessions.load(std::memory_order_relaxed);
    }

    session_profile_t profile(const session_t &session) {
      return session_profile_t {
        .device_name = session.device_name,
        .width = session.config.monitor.width,
        .height = session.config.monitor.height,
        .bitrate_kbps = session.config.monitor.bitrate,
        .video_format = session.config.monitor.videoFormat,
        .dynamic_range = session.config.monitor.dynamicRange,
        .requested_fps = session.requested_fps,
        .session_target_fps = session.session_target_fps,
      };
    }

    state_e state(session_t &session) {
      return session.state.load(std::memory_order_relaxed);
    }

#ifdef POLARIS_TESTS
    std::mutex host_start_test_mutex;
    std::function<void()> host_start_abort_hook;

    void set_host_start_abort_hook_for_tests(std::function<void()> hook) {
      std::scoped_lock lock {host_start_test_mutex};
      host_start_abort_hook = std::move(hook);
    }

    unsigned exchange_active_count_for_tests(unsigned count) {
      return running_sessions.exchange(count);
    }

    unsigned exchange_active_host_count_for_tests(unsigned count) {
      return running_host_sessions.exchange(count);
    }

    bool abort_host_start_for_tests() {
      std::function<void()> hook;
      {
        std::scoped_lock lock {host_start_test_mutex};
        hook = host_start_abort_hook;
      }
      if (!hook) return false;
      hook();
      return true;
    }

    stream_packets::destination_t packet_destination_for_tests(session_t &session) {
      return session.packet_owner.destination();
    }

    bool control_ended_for_tests(session_t &session) {
      return session.controlEnd.peek();
    }

    std::chrono::steady_clock::time_point register_control_session_for_tests(session_t &session) {
      control_server_t server {};
      server.register_session(session);
      // Observe the same published list used by the control thread, without
      // starting sockets, media threads or the singleton host runtime.
      auto lock = server._sessions.lock();
      return server._sessions->front()->pingTimeout;
    }

    void set_history_journal_for_tests(session_t &session, play_history::journal_t &journal) {
      session.history_fixture = &journal;
    }

    void complete_history_frame_for_tests(session_t &session, const video::packet_raw_t &packet,
                                          stream_frame_feedback::send_disposition_e disposition) {
      note_sent_frame(session, packet, disposition);
    }

    void set_state_for_tests(session_t &session, state_e state) {
      session.state.store(state, std::memory_order_relaxed);
    }

    int await_first_ping_for_tests(session_t &session, std::optional<std::string> ping) {
      auto messages = std::make_shared<message_queue_t::element_type>(30);
      if (ping) {
        messages->raise(udp::endpoint {}, std::move(*ping));
      }
      udp::endpoint peer;
      return await_first_ping(&session, messages, socket_e::video, session.video.ping_payload, peer);
    }

    bool control_connected_for_tests(const session_t &session) {
      return session.control.peer != nullptr;
    }

    struct control_wire_for_tests_t::impl_t {
      control_server_t server;
    };

    control_wire_for_tests_t::control_wire_for_tests_t():
        impl {std::make_unique<impl_t>()} {
      impl->server.bind(net::IPV4, 0);
    }

    control_wire_for_tests_t::~control_wire_for_tests_t() = default;

    std::uint16_t control_wire_for_tests_t::port() const {
      if (!impl->server._host) {
        return 0;
      }
      ENetAddress address {};
      if (enet_socket_get_address(impl->server._host->socket, &address)) {
        return 0;
      }
      // from_sockaddr_ex() keeps the port in network byte order.
      return util::endian::big<std::uint16_t>(platf::from_sockaddr_ex((sockaddr *) &address.address).first);
    }

    void control_wire_for_tests_t::publish(session_t &session) {
      session.control.expected_peer_address = "127.0.0.1";
      impl->server.register_session(session);
    }

    void control_wire_for_tests_t::service(std::chrono::milliseconds timeout) {
      impl->server.expire_retiring_peers(std::chrono::steady_clock::now());
      impl->server.iterate(timeout);
    }

    bool control_wire_for_tests_t::turn(session_t &session, bool host_running) {
      auto lg = impl->server._sessions.lock();
      const auto pos = std::find(std::begin(*impl->server._sessions), std::end(*impl->server._sessions), &session);
      if (pos == std::end(*impl->server._sessions)) {
        return true;
      }
      if (!retire_ending_control_session(&impl->server, &session, host_running, std::chrono::steady_clock::now())) {
        return false;
      }
      impl->server._sessions->erase(pos);
      session.controlEnd.raise(true);
      return true;
    }

    std::size_t control_wire_for_tests_t::retiring_peers() const {
      return impl->server._retiring_peers.size();
    }

    std::optional<std::uint32_t> control_termination_code_for_tests(session_t &session) {
      return control_termination_code(session);
    }

    safe::mail_t mail_for_tests(session_t &session) {
      return session.mail;
    }

    const video::config_t &frozen_video_config_for_tests(const session_t &session) {
      return session.config.monitor;
    }

#ifdef __linux__
    std::shared_ptr<multiseat::input::worker_launch_connection_t>
    worker_connection_for_tests(const session_t &session) {
      std::scoped_lock lock {session.multiseat_input_binding_mutex};
      return session.worker_connection ? session.worker_connection->connection : nullptr;
    }

    bool route_multiseat_input_for_tests(
      session_t &session,
      std::span<const std::uint8_t> packet
    ) {
      std::scoped_lock lock {session.multiseat_input_binding_mutex};
      return session.multiseat_input &&
             session.multiseat_input->route_input(packet).status ==
               multiseat::input::moonlight_route_status_e::applied;
    }
#endif
#endif

    inline bool send(session_t& session, const std::string_view &payload) {
      return session.broadcast_ref->control_server.send(payload, session.control.peer);
    }

    std::string uuid(const session_t& session) {
      return session.device_uuid;
    }

    std::string session_token(const session_t& session) {
      return session.session_token;
    }

    std::uint32_t launch_session_id(const session_t& session) {
      return session.launch_session_id;
    }

    std::uint64_t launch_lifecycle_generation(const session_t& session) {
      return session.launch_lifecycle_generation;
    }

    std::uint64_t generation(const session_t &session) {
      return session.session_generation;
    }

    bool uuid_match(const session_t &session, const std::string_view& uuid) {
      return session.device_uuid == uuid;
    }

    bool is_watch_only(const session_t &session) {
      return session.watch_only;
    }

    bool has_controllers(const session_t &session) {
      // A watcher sees the stream and sends nothing, so it holds no pad of its own.
      return !session.watch_only && !!(session.permission & crypto::PERM::input_controller);
    }

#ifdef __linux__
    bool has_mirror_keyboard(const session_t &session) {
      return session.mirror_desktop_keyboard && !session.watch_only && !session.multiseat_input &&
             !!(session.permission & crypto::PERM::input_kbd);
    }
#endif

    bool update_device_info(session_t& session, const std::string& name, const crypto::PERM& newPerm) {
#ifdef __linux__
      const auto previous_inputs = static_cast<std::uint32_t>(
        session.permission & crypto::PERM::_all_inputs
      );
      const auto updated_inputs = static_cast<std::uint32_t>(
        newPerm & crypto::PERM::_all_inputs
      );
      const bool bound_input_permissions_changed =
        session.multiseat_input && previous_inputs != updated_inputs;
#endif
      session.permission = newPerm;
      if (!(newPerm & crypto::PERM::_allow_view)) {
        BOOST_LOG(debug) << "Session: View permission revoked for [" << session.device_name << "], disconnecting...";
        graceful_stop(session);
        return true;
      }

#ifdef __linux__
      if (bound_input_permissions_changed) {
        BOOST_LOG(info) << "Session: Multiseat input permission changed for ["sv
                        << session.device_name
                        << "], reconnecting with a fresh immutable binding"sv;
        graceful_stop(session);
        return true;
      }
#endif

      BOOST_LOG(debug) << "Session: Permission updated for [" << session.device_name << "]";

      if (session.device_name != name) {
        BOOST_LOG(debug) << "Session: Device name changed from [" << session.device_name << "] to [" << name << "]";
        session.device_name = name;
      }

      return false;
    }

#ifdef __linux__
    multiseat_input_bind_status_e bind_multiseat_input(
      session_t &session,
      multiseat::input::authority_t &authority,
      multiseat::input::moonlight_session_binding_registry_t &binding_registry,
      multiseat::seat_handle_t handle,
      std::shared_ptr<
        multiseat::input::moonlight_controller_feedback_hub_t
      > feedback_hub,
      bool controller_feedback,
      multiseat::input::worker_connection_selection_t worker_connection
    ) {
      std::scoped_lock lock {session.multiseat_input_binding_mutex};
      if (session.state.load(std::memory_order_acquire) != state_e::STOPPED ||
          session.multiseat_input_selection_closed || !session.packet_owner.destination().acquire()) {
        return multiseat_input_bind_status_e::invalid_session_state;
      }
      if (session.multiseat_input) {
        return multiseat_input_bind_status_e::already_bound;
      }
      if (worker_connection.required != static_cast<bool>(worker_connection.connection) ||
          (!worker_connection.required && session.launch_worker_connection_required &&
           session.launch_worker_connection_required->load()) ||
          (worker_connection.required &&
           (!(session.permission & crypto::PERM::_allow_view) ||
            !worker_connection.connection->matches_stream(session.launch_session_id,
              session.launch_lifecycle_generation, session.device_uuid, handle,
              session.launch_worker_connection_required)))) {
        return multiseat_input_bind_status_e::worker_connection_rejected;
      }

      auto feedback_queue = session.control.feedback_queue;
      auto opened = multiseat::input::open_moonlight_live_session(
        authority,
        binding_registry,
        {
          .key = {
            .launch_session_id = session.launch_session_id,
            .session_generation = session.session_generation,
          },
          .input_permissions = multiseat_permissions(session.permission, worker_connection.required),
        },
        std::move(handle),
        std::move(feedback_hub),
        [feedback_queue](const multiseat::input::moonlight_feedback_t &feedback) {
          if (!feedback_queue) {
            return multiseat::input::moonlight_feedback_mailbox_result_e::closed;
          }
          feedback_queue->raise(feedback.message);
          return multiseat::input::moonlight_feedback_mailbox_result_e::queued;
        },
        controller_feedback
      );
      if (opened.status !=
            multiseat::input::moonlight_live_session_open_status_e::opened ||
          !opened.session) {
        BOOST_LOG(warning)
          << "Session: Refusing multiseat input binding for ["sv
          << session.device_name << "] (status "sv
          << static_cast<int>(opened.status) << ')';
        return multiseat_input_bind_status_e::open_failed;
      }

      std::unique_ptr<worker_connection_owner_t> worker_owner;
      if (worker_connection.required) {
        if (!worker_connection.connection->try_claim(session.session_generation)) {
          return multiseat_input_bind_status_e::worker_connection_rejected;
        }
        auto retire_failed_claim = util::fail_guard([&] { worker_connection.connection->retire(); });
        worker_owner = std::make_unique<worker_connection_owner_t>(worker_connection.connection);
        retire_failed_claim.disable();
      }

      session.multiseat_input = std::move(opened.session);
      session.worker_connection_required = worker_connection.required;
      session.worker_connection = std::move(worker_owner);
      BOOST_LOG(info) << "Session: Bound authenticated multiseat input for ["sv
                      << session.device_name << "]"sv;
      return multiseat_input_bind_status_e::bound;
    }

    bool multiseat_input_bound(const session_t &session) {
      std::scoped_lock lock {session.multiseat_input_binding_mutex};
      return static_cast<bool>(session.multiseat_input);
    }

    bool multiseat_input_bound_to(const session_t &session, std::uint64_t generation) {
      std::scoped_lock lock {session.multiseat_input_binding_mutex};
      return generation != 0 && session.session_generation == generation &&
             session.multiseat_input && session.multiseat_input->accepting() &&
             !session.multiseat_input_selection_closed &&
             (!session.worker_connection_required ||
              (session.worker_connection && session.worker_connection->connection->bound_to(generation)));
    }
#endif

    void stop(session_t &session) {
      while_starting_do_nothing(session.state);
      if (session.native_reception) session.native_reception->retire();
      retire_media(session);
      auto expected = state_e::RUNNING;
      const auto already_stopping = !session.state.compare_exchange_strong(expected, state_e::STOPPING);
      // Raised before the Space's input and its worker connection are let go. Letting go closes the
      // worker's transport, and the media pump that sees its transport close asks whether the stream
      // was told to end. With the order the other way round the answer was still no, and a player
      // leaving a Space was logged as "Worker media failed: the worker transport ended".
      if (!already_stopping) {
        session.shutdown_event->raise(true);
      }
#ifdef __linux__
      close_multiseat_input(session);
#endif
    }

    void graceful_stop(session_t &session) {
      // controlEnd is an acknowledgement, not a stop request. Raising it here
      // lets RTSP destroy the cipher while the control thread still decrypts.
      session.graceful_stop_requested.store(true, std::memory_order_release);
      stop(session);
    }

    void join(session_t &session) {
      retire_media(session);
      // Declared before the teardown guards so disk work runs after the watchdog and locks are released.
      auto flush_history = util::fail_guard([&session]() {
        if (session.history_started.load(std::memory_order_relaxed)) history_journal(session).flush();
      });
#ifdef __linux__
      close_multiseat_input(session);
#endif
      // Current Nvidia drivers have a bug where NVENC can deadlock the encoder thread with hardware-accelerated
      // GPU scheduling enabled. If this happens, we will terminate ourselves and the service can restart.
      // The alternative is that Sunshine can never start another session until it's manually restarted.
      auto task = []() {
        BOOST_LOG(fatal) << "Hang detected! Session failed to terminate in 10 seconds."sv;
        logging::log_flush();
        lifetime::debug_trap();
      };
      auto force_kill = task_pool.pushDelayed(task, 10s).task_id;
      auto fg = util::fail_guard([&force_kill]() {
        // Cancel the kill task if we manage to return from this function
        task_pool.cancel(force_kill);
      });

      BOOST_LOG(debug) << "Waiting for video to end..."sv;
#ifdef __linux__
      auto pending_start_cancel = session_media::cancel_pending_starts(&session);
#endif
      session.videoThread.join();
      BOOST_LOG(debug) << "Waiting for audio to end..."sv;
      session.audioThread.join();
      // Producers are quiescent; reject queued packets and wait for a send
      // already admitted on either shared broadcaster before retiring state.
      session.packet_owner.close_and_wait();
      BOOST_LOG(debug) << "Waiting for control to end..."sv;
      session.controlEnd.view();
      // Reset input on session stop to avoid stuck repeated keys
      BOOST_LOG(debug) << "Resetting Input..."sv;
      if (session.input) {
        input::reset(session.input);
      }

      if (!session.undo_cmds.empty()) {
        auto exec_thread = std::thread([cmd_list = session.undo_cmds]{
          for (auto &cmd : cmd_list) {
            std::error_code ec;
            auto env = proc::proc.get_env();
            boost::filesystem::path working_dir = proc::find_working_directory(cmd.cmd, env);
            auto child = platf::run_command(cmd.elevated, true, cmd.cmd, working_dir, env, nullptr, ec, nullptr);
            BOOST_LOG(info) << "Spawning client undo command ["sv << cmd.cmd << "] in ["sv << working_dir << ']';
            if (ec) {
              BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd.cmd << "]: System: "sv << ec.message();
            } else {
              child.detach();
            }
          }
        });

        exec_thread.detach();
      }

      // Serialize the last-generation teardown with the next generation's
      // admission. Either the new stream joins the still-shared generation
      // and remains ineligible for Auto Fix, or it starts after this block has
      // cleared every per-stream observation.
      std::unique_lock<std::mutex> generation_boundary_lock {
        stream_generation_boundary_mutex
      };

      // Producers have joined and packet_owner.close_and_wait() has drained
      // admitted deliveries. Retire replay input here so late queued packets
      // cannot repopulate this generation's buffer. Admission uses this same
      // generation boundary lock.
      stream_recorder::session_ended(session.session_generation);

      // Remove this client from multi-client stats
      doctor_actions::session_ended(session.device_uuid, session.session_generation);
      stream_stats::remove_client(
        session.control.expected_peer_address, session.session_generation
      );
      stream_stats::stop_session_timing(session.device_uuid, session.session_generation);

      // If this is the last session, invoke the platform callbacks
      auto remaining = --running_sessions;
      BOOST_LOG(info) << "Session ended for ["sv << session.device_name << "] [active sessions: "sv << remaining << "]"sv;

      // The client told us which pad it wanted, after the pad it got had already been
      // created. Keep it, so the next launch from this device starts the right one.
      nvhttp::remember_client_controller_type(
        session.device_uuid,
        stream_stats::client_declared_controller_type()
      );

      bool temporary_authorization_expired = false;
      if (session.temporary_authorization ||
          nvhttp::is_temporary_client_authorization(session.device_uuid)) {
        const auto same_device = rtsp_stream::session_snapshot(session.device_uuid);
        if (same_device.requester_role == rtsp_stream::session_role_e::none) {
          temporary_authorization_expired =
            nvhttp::expire_temporary_client_authorization(session.device_uuid);
        }
      }

      bool paused_for_resume = false;
      if (uses_host_process(session) && --running_host_sessions == 0) {
        bool revert_display_config {config::video.dd.config_revert_on_disconnect};
        if (proc::proc.running()) {
          if (proc::proc.session_shutdown_requested()) {
            BOOST_LOG(info) << "Skipping pause because host shutdown is already in progress"sv;
          } else if (temporary_authorization_expired ||
                     proc::proc.session_requires_immediate_teardown_on_disconnect()) {
            BOOST_LOG(info) << (temporary_authorization_expired ?
              "Temporary client disconnected; ending the app session instead of keeping it resumable"sv :
              "Desktop Takeover client disconnected; restoring the physical desktop immediately"sv);
            proc::proc.terminate();
          } else {
            // The ending media generation, so pause can tell this session's retained end from another's.
            proc::proc.pause(session.session_generation);
            paused_for_resume = proc::proc.running() > 0;
            revert_display_config = !paused_for_resume && revert_display_config;
          }
        } else {
          // We have no app running and also no clients anymore.
          revert_display_config = true;
        }

        if (revert_display_config) {
          display_device::revert_configuration();
        }

        if (paused_for_resume) schedule_disconnect_resume_timeout(proc::proc.get_last_run_app_name());
      }

      if (remaining == 0) {
        platf::streaming_will_stop();

        // Clear stream stats when all sessions end
        stream_stats::update_stream_active(false);
        if (paused_for_resume) {
          confighttp::set_session_state(confighttp::session_state_e::paused);
          confighttp::emit_session_event("stream_paused", "Session paused; reconnect to resume");
        } else if (!uses_host_process(session) || !proc::proc.session_shutdown_requested()) {
          // An owner stop still has process/display cleanup to finish. Its
          // transaction publishes idle after those resources have drained.
          if (uses_host_process(session)) session::cancel_disconnect_resume_timeout();
          confighttp::set_session_state(confighttp::session_state_e::idle);
          confighttp::emit_session_event("stream_ended", "All sessions ended");
        }
      }
    }

    int start(session_t &session, const std::string &addr_string) {
      std::unique_lock<std::mutex> generation_boundary_lock {
        stream_generation_boundary_mutex
      };

#ifdef __linux__
      auto abort_multiseat_start = util::fail_guard([&session]() {
        close_multiseat_input(session);
      });
#endif

      const auto retained_gamepad = has_controllers(session) ?
        proc::proc.retained_gamepad_for_owner(session.device_uuid) : nullptr;

      // Enforce max_sessions limit
      auto max_sessions = config::stream.max_sessions;
      if (max_sessions > 0) {
        auto current_count = running_sessions.load(std::memory_order_relaxed);
        if (static_cast<int>(current_count) >= max_sessions) {
          BOOST_LOG(warning) << "Rejecting new session from "sv << addr_string
                             << ": max_sessions limit reached ("sv << current_count << "/"sv << max_sessions << ")"sv;
          return -1;
        }
      }

#ifdef __linux__
      // A launch that requires a worker is checked after activation, below,
      // where whether one was actually bound is known.
      const auto multiseat_activation =
        multiseat::input::activate_registered_moonlight_session(session);
      switch (multiseat_activation) {
        case multiseat::input::moonlight_session_activation_status_e::not_installed:
        case multiseat::input::moonlight_session_activation_status_e::unselected:
        case multiseat::input::moonlight_session_activation_status_e::bound:
          break;
        case multiseat::input::moonlight_session_activation_status_e::gate_disabled:
        case multiseat::input::moonlight_session_activation_status_e::selected_binding_failed:
        case multiseat::input::moonlight_session_activation_status_e::selection_in_progress:
        case multiseat::input::moonlight_session_activation_status_e::selection_cancelled:
        case multiseat::input::moonlight_session_activation_status_e::gate_closed:
        case multiseat::input::moonlight_session_activation_status_e::invalid_session:
          BOOST_LOG(warning)
            << "Refusing stream at the multiseat input activation gate (status "sv
            << static_cast<int>(multiseat_activation) << ')';
          return -1;
      }
      {
        std::scoped_lock lock {session.multiseat_input_binding_mutex};
        // A selected worker must never fall through to singleton host capture,
        // so a session that requires one starts only with its reservation in
        // hand, and only when that reservation still answers for this stream.
        // The launch's own requirement counts too: it outlives a gate that was
        // retired, or a selection that never reached this allocation.
        const bool requires_worker =
          session.worker_connection_required ||
          (session.launch_worker_connection_required &&
           session.launch_worker_connection_required->load());
        if (requires_worker &&
            (!session.worker_connection ||
             !session.worker_connection->connection->stream_connection(session.session_generation)
                .connected())) {
          BOOST_LOG(warning) << "Refusing stream: its worker connection is not available"sv;
          return -1;
        }
#ifdef POLARIS_TESTS
        if (abort_host_start_for_tests()) return -1;
#endif
        session.multiseat_input_selection_closed = true;
        if (!session.multiseat_input) {
          session.input = input::alloc(session.mail, has_controllers(session),
            retained_gamepad, session.device_uuid);
        }
      }
#else
#ifdef POLARIS_TESTS
      if (abort_host_start_for_tests()) return -1;
#endif
      session.input = input::alloc(session.mail, has_controllers(session),
            retained_gamepad, session.device_uuid);
#endif

      if (!session.input
#ifdef __linux__
          && !session.multiseat_input
#endif
      ) return -1;

      session.broadcast_ref = broadcast.ref();
      if (!session.broadcast_ref) {
        return -1;
      }

      session.control.expected_peer_address = addr_string;
      BOOST_LOG(debug) << "Expecting incoming session connections from "sv << addr_string;

#ifdef __linux__
      // Xorg hotplugs the evdev keyboard asynchronously. Finish preparation before
      // registering the session that can send its first down/up to the input queue.
      if (has_mirror_keyboard(session)) {
        input::prepare_x11_mirror_keyboard();
      }
#endif

      // Insert this session into the session list
      session.broadcast_ref->control_server.register_session(session);

      auto addr = boost::asio::ip::make_address(addr_string);
      session.video.peer.address(addr);
      session.video.peer.port(0);

      session.audio.peer.address(addr);
      session.audio.peer.port(0);

      // Initialize controller state before the encoder thread publishes its
      // runtime-update capability. Resetting after the thread starts can erase
      // that capability and silently leave a supported encoder inactive.
      doctor_actions::session_started(
        session.device_uuid,
        session.session_generation,
        session.session_token,
        session.config.monitor.bitrate
      );
      adaptive_bitrate::configure_fec_budget(session.session_generation,
        session.config.bitrate_request,
        (session.config.mlFeatureFlags & fec_status::client_feature_flag) != 0);
      // A PyroWave stream gets a Live Tuning floor of its own, half what the codec's model advises for
      // it on a device's own screen, never above the client's request. After session_started(), which
      // reloads the controller for this stream, and before the encoder publishes anything.
      if (session.config.monitor.videoFormat == video::VIDEO_FORMAT_PYROWAVE) {
        const auto &request = session.config.bitrate_request;
        const auto advice = pyrowave_advice::advise(
          session.config.monitor.width,
          session.config.monitor.height,
          static_cast<int>(std::lround(av_q2d(video::encoding_framerate_to_rational(session.config.monitor)))),
          session.config.monitor.chromaSamplingType == 1,
          pyrowave_advice::stream_link(&request, config::stream.fec_percentage),
          config::video.max_bitrate
        );
        if (advice.valid) {
          adaptive_bitrate::set_session_floor(advice.floor_encoder_kbps, "pyrowave_advice");
          BOOST_LOG(info) << "PyroWave: Live Tuning cuts this stream no lower than "sv
                          << adaptive_bitrate::get_state().min_bitrate_kbps << " kbps at the encoder, half the "sv
                          << advice.far_encoder_kbps << " kbps its model advises at "sv << pyrowave_advice::k_far_target_db
                          << " dB on a device's own screen"sv;
        }
      }

      // Select replay input from admitted lifecycle state before a producer can
      // publish a packet. This is host recorder policy, not client permission.
      // Watchers/input-only sessions are never the sole eligible replay source;
      // any overlap suspends replay until only one eligible session remains.
      stream_recorder::session_started(
        session.session_generation,
        !session.watch_only && !session.vrr.watch_or_input_only,
        session.config.monitor.videoFormat
      );
      session.audioThread = std::thread {audioThread, &session};
      session.videoThread = std::thread {videoThread, &session};

      session.state.store(state_e::RUNNING, std::memory_order_relaxed);

      const std::string codec_name {session_codec_name(session)};
      stream_recorder::set_active_video_format(session.config.monitor.videoFormat);

      // Track this client in multi-client stats
      stream_stats::add_client(
        addr_string, session.device_name, session.session_generation,
        stream_stats::client_family_for_stream(session.client_family)
      );
      stream_stats::configure_client_fec_feedback(session.session_generation, session.config.mlFeatureFlags);
      // Frozen in alloc(); recorded once against this generation's own entry.
      stream_stats::record_vrr_session(session.vrr);
      stream_stats::start_session_timing(
        session.device_uuid, session.session_generation, session.session_token,
        session.frame_submission_ledger,
        session.watch_only ? std::string {} : session.frame_submission_launch_nonce,
        session.native_reception
      );
      stream_stats::update_session_targets(
        session.requested_fps > 0 ? static_cast<double>(session.requested_fps) / 1000.0 : 0.0,
        session.session_target_fps > 0 ? static_cast<double>(session.session_target_fps) / 1000.0 : 0.0,
        av_q2d(video::encoding_framerate_to_rational(session.config.monitor)),
        session.pacing_policy,
        session.optimization_source,
        session.optimization_confidence,
        session.optimization_cache_status,
        session.optimization_reasoning,
        session.optimization_normalization_reason,
        session.optimization_recommendation_version,
        session.paired_target_bitrate_kbps,
        adaptive_bitrate::get_state().base_bitrate_kbps
      );
      stream_stats::update_dynamic_range(session.config.monitor.dynamicRange);
      stream_stats::update_video_stats(addr_string,
        0,  // fps starts at 0
        session.config.monitor.bitrate,
        0,  // encode_time_ms
        codec_name,
        session.config.monitor.width,
        session.config.monitor.height,
        std::string_view {},
        session.session_generation
      );

      stream_stats::record_stream_request(
        session.session_generation,
        session.config.monitor.chromaSamplingType == 1,
        session.config.bitrate_request
      );

      // Update legacy single-client stats for backward compatibility
      stream_stats::update_stream_active(true, session.device_name, addr_string);
      // A watcher streams the owner's mode, so the owner's decision stays the one reported.
      if (!session.watch_only && !session.display_mode_applied.empty()) {
        stream_stats::record_display_mode_decision(
          session.display_mode_requested,
          session.display_mode_applied,
          session.display_mode_pinned_by_host
        );
      }
      stream_stats::update_video_stats(
        0,  // fps starts at 0
        session.config.monitor.bitrate,
        0,  // encode_time_ms
        codec_name,
        session.config.monitor.width,
        session.config.monitor.height,
        std::string_view {},
        session.session_generation
      );

      // If this is the first session, invoke the platform callbacks
      auto session_num = ++running_sessions;
      if (session_num == 1) {
        platf::streaming_will_start();
      }
      if (uses_host_process(session) && ++running_host_sessions == 1) {
        cancel_disconnect_resume_timeout();
        proc::proc.resume();
      }
      generation_boundary_lock.unlock();

      BOOST_LOG(info) << "Session started for ["sv << session.device_name << "] from "sv << addr_string
                      << " [active sessions: "sv << session_num << "]"sv;
      // The codec a client chose was never in the log, so a stream that failed on the client's
      // decoder read the same as any other.
      BOOST_LOG(info) << stream_start::describe_negotiated_stream({
        .client = session.device_name,
        .codec = codec_name,
        .dynamic_range = session.config.monitor.dynamicRange,
        .chroma_sampling = session.config.monitor.chromaSamplingType,
        .width = session.config.monitor.width,
        .height = session.config.monitor.height,
        .fps = av_q2d(video::framerate_to_rational(session.config.monitor)),
      });

      confighttp::set_session_state(confighttp::session_state_e::streaming);
      confighttp::emit_session_event("stream_active", "Streaming to " + session.device_name);

      if (!session.do_cmds.empty()) {
        auto exec_thread = std::thread([cmd_list = session.do_cmds]{
          for (auto &cmd : cmd_list) {
            std::error_code ec;
            auto env = proc::proc.get_env();
            boost::filesystem::path working_dir = proc::find_working_directory(cmd.cmd, env);
            auto child = platf::run_command(cmd.elevated, true, cmd.cmd, working_dir, env, nullptr, ec, nullptr);
            BOOST_LOG(info) << "Spawning client do command ["sv << cmd.cmd << "] in ["sv << working_dir << ']';
            if (ec) {
              BOOST_LOG(warning) << "Couldn't spawn ["sv << cmd.cmd << "]: System: "sv << ec.message();
            } else {
              child.detach();
            }
          }
        });

        exec_thread.detach();
      }

#ifdef __linux__
      abort_multiseat_start.disable();
#endif
      return 0;
    }

    std::shared_ptr<session_t> alloc(config_t &config, rtsp_stream::launch_session_t &launch_session) {
      auto session = std::make_shared<session_t>();
      session->capture_preparation = launch_session.capture_preparation.load();

      auto mail = std::make_shared<safe::mail_raw_t>();

      session->shutdown_event = mail->event<bool>(mail::shutdown);
      session->frame_conversion_failed = mail->event<bool>(mail::frame_conversion_failed);
      session->launch_session_id = launch_session.id;
#ifdef __linux__
      session->launch_worker_connection_required = launch_session.worker_connection_requirement();
#endif
      session->launch_lifecycle_generation =
        launch_session.lifecycle_generation.value_or(0);
      session->device_name = launch_session.device_name;
      session->device_uuid = launch_session.unique_id;
      if (!launch_session.watch_only && !launch_session.input_only) session->history_game_uuid = launch_session.history_game_uuid;
      session->client_family = launch_session.client_family;
      session->session_token = launch_session.session_token;
      session->frame_submission_launch_nonce = launch_session.frame_submission_launch_nonce;
      session->session_generation = next_session_generation.fetch_add(1, std::memory_order_relaxed);
      try {
        session->frame_submission_ledger =
          std::make_shared<stream_frame_feedback::sender_ledger_t>(session->session_generation);
      } catch (const std::bad_alloc &) {
        // Diagnostic retention must never fail a stream; its receipts then say the ledger is unavailable.
        session->frame_submission_ledger.reset();
      }
      if (config.native_reception_enabled && session->frame_submission_ledger) {
        try {
          session->native_reception = std::make_shared<stream_native_reception::scope_t>(
            session->session_generation, session->frame_submission_ledger, true,
            (config.encryptionFlagsEnabled & SS_ENC_VIDEO) != 0);
          if (vrr_trace::enabled()) session->native_reception_trace_scope = vrr_trace::next_id();
        } catch (const std::bad_alloc &) {
          // Optional diagnostic retention cannot fail a stream or change negotiated encryption.
          session->native_reception.reset();
        }
      }
      session->requested_fps = launch_session.requested_fps;
      session->session_target_fps = launch_session.fps;
      session->pacing_policy = launch_session.pacing_policy;
      session->optimization_source = launch_session.optimization_source;
      session->optimization_confidence = launch_session.optimization_confidence;
      session->optimization_cache_status = launch_session.optimization_cache_status;
      session->optimization_reasoning = launch_session.optimization_reasoning;
      session->optimization_normalization_reason = launch_session.optimization_normalization_reason;
      session->optimization_recommendation_version = launch_session.optimization_recommendation_version;
      session->display_mode_requested = launch_session.display_mode_requested;
      session->display_mode_applied = launch_session.display_mode_applied;
      session->display_mode_pinned_by_host = launch_session.display_mode_pinned_by_host;
      session->paired_target_bitrate_kbps = launch_session.paired_target_bitrate_kbps.value_or(0);
      session->permission = launch_session.perm;
      session->watch_only = launch_session.watch_only;
      session->mirror_desktop_keyboard = launch_session.input_capabilities.mirror_desktop_keyboard;
      session->temporary_authorization = launch_session.temporary_authorization;
      session->vrr = vrr_policy::make_record(
        session->session_generation,
        launch_session.vrr_requested,
        launch_session.vrr_admission,
        launch_session.watch_only,
        launch_session.input_only
      );

      session->do_cmds = std::move(launch_session.client_do_cmds);
      session->undo_cmds = std::move(launch_session.client_undo_cmds);

      session->config = config;
      session->config.monitor.session_generation = session->session_generation;
      session->config.monitor.client_media_feedback_expected = session->client_family == "nova";
      if (vrr_trace::enabled()) session->config.monitor.trace_display_policy = launch_session.trace_display_policy;
      session->vrr.host_source_pacing = config::video.vrr_source_pacing;
      session->config.monitor.vrr_pacing = {
        session->vrr.host_source_pacing, session->vrr.requested, session->vrr.watch_or_input_only
      };

      session->control.connect_data = launch_session.control_connect_data;
      session->control.feedback_queue = mail->queue<platf::gamepad_feedback_msg_t>(mail::gamepad_feedback);
      session->control.hdr_queue = mail->event<video::hdr_info_t>(mail::hdr);
      session->control.legacy_input_enc_iv = launch_session.iv;
      session->control.cipher = crypto::cipher::gcm_t {
        launch_session.gcm_key,
        false
      };

      session->video.idr_events = mail->event<bool>(mail::idr);
      session->video.invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);
      session->video.lowseq = 0;
      session->video.ping_payload = launch_session.av_ping_payload;
      if (config.encryptionFlagsEnabled & SS_ENC_VIDEO) {
        BOOST_LOG(info) << "Video encryption enabled"sv;
        session->video.cipher = crypto::cipher::gcm_t {
          launch_session.gcm_key,
          false
        };
        session->video.gcm_iv_counter = 0;
      }

      constexpr auto max_block_size = crypto::cipher::round_to_pkcs7_padded(2048);

      util::buffer_t<char> shards {RTPA_TOTAL_SHARDS * max_block_size};
      util::buffer_t<uint8_t *> shards_p {RTPA_TOTAL_SHARDS};

      for (auto x = 0; x < RTPA_TOTAL_SHARDS; ++x) {
        shards_p[x] = (uint8_t *) &shards[x * max_block_size];
      }

      // Audio FEC spans multiple audio packets,
      // therefore its session specific
      session->audio.shards = std::move(shards);
      session->audio.shards_p = std::move(shards_p);

      session->audio.fec_packet.rtp.header = 0x80;
      session->audio.fec_packet.rtp.packetType = 127;
      session->audio.fec_packet.rtp.timestamp = 0;
      session->audio.fec_packet.rtp.ssrc = 0;

      session->audio.fec_packet.fecHeader.payloadType = 97;
      session->audio.fec_packet.fecHeader.ssrc = 0;

      session->audio.cipher = crypto::cipher::cbc_t {
        launch_session.gcm_key,
        true
      };

      session->audio.ping_payload = launch_session.av_ping_payload;
      session->audio.avRiKeyId = util::endian::big(*(std::uint32_t *) launch_session.iv.data());
      session->audio.sequenceNumber = 0;
      session->audio.timestamp = 0;

      session->control.peer = nullptr;
      session->state.store(state_e::STOPPED, std::memory_order_relaxed);

      session->mail = std::move(mail);

      return session;
    }
  }  // namespace session
}  // namespace stream
