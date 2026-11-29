/**
 * @file src/rtsp.cpp
 * @brief Definitions for RTSP streaming.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

extern "C" {
#include <moonlight-common-c/src/Limelight-internal.h>
#include <moonlight-common-c/src/Rtsp.h>
}

// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <format>
#include <limits>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// lib includes
#include <boost/asio.hpp>
#include <boost/bind.hpp>

// local includes
#include "config.h"
#include "entry_handler.h"
#include "globals.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "process.h"
#include "rtsp.h"
#include "rtsp_content_length.h"
#include "rtsp_handler_parsing.h"
#include "stream.h"
#include "stream_bitrate.h"
#include "stream_native_reception.h"
#include "sync.h"
#include "video.h"
#ifdef POLARIS_BUILD_PYROWAVE
  #include "src/platform/linux/pyrowave_encode.h"
#endif

#ifdef __linux__
  #include "platform/linux/multiseat_moonlight_runtime.h"
  #include "platform/linux/multiseat_launch_service.h"
#endif

namespace asio = boost::asio;

using asio::ip::tcp;
using asio::ip::udp;

using namespace std::literals;

namespace rtsp_stream {
  void free_msg(PRTSP_MESSAGE msg) {
    freeMessage(msg);

    delete msg;
  }

  namespace {
    bool worker_media_matches_launch(const launch_session_t &launch, const stream::config_t &config) {
      const auto fps = launch.fps / 1000;
      return launch.fps > 0 && launch.fps % 1000 == 0 &&
        config.monitor.videoFormat == 0 && config.monitor.dynamicRange == 0 &&
        config.monitor.chromaSamplingType == 0 && config.monitor.enableIntraRefresh == 0 &&
        config.audio.channels == 2 && config.audio.packetDuration == 5 &&
        config.monitor.width == launch.width && config.monitor.height == launch.height &&
        config.monitor.framerate == fps &&
        av_cmp_q(video::framerate_to_rational(config.monitor), AVRational {fps, 1}) == 0 &&
        av_cmp_q(video::encoding_framerate_to_rational(config.monitor), AVRational {fps, 1}) == 0;
    }

    std::optional<std::string> worker_media_mismatch(const launch_session_t &launch, const stream::config_t &config) {
      if (worker_media_matches_launch(launch, config)) {
        return std::nullopt;
      }
      std::vector<std::string_view> fields;
      const auto fps = launch.fps / 1000;
      const bool valid_launch_rate = launch.fps > 0 && launch.fps % 1000 == 0;
      if (!valid_launch_rate) fields.emplace_back("launch frame rate");
      if (config.monitor.videoFormat != 0) fields.emplace_back("codec");
      if (config.monitor.dynamicRange != 0) fields.emplace_back("dynamic range");
      if (config.monitor.chromaSamplingType != 0) fields.emplace_back("chroma");
      if (config.monitor.enableIntraRefresh != 0) fields.emplace_back("intra refresh");
      if (config.audio.channels != 2) fields.emplace_back("audio channels");
      if (config.audio.packetDuration != 5) fields.emplace_back("audio packet duration");
      if (config.monitor.width != launch.width) fields.emplace_back("width");
      if (config.monitor.height != launch.height) fields.emplace_back("height");
      if (valid_launch_rate) {
        if (config.monitor.framerate != fps) {
          fields.emplace_back("frame rate");
        } else {
          if (av_cmp_q(video::framerate_to_rational(config.monitor), AVRational {fps, 1}) != 0)
            fields.emplace_back("stream cadence");
          if (av_cmp_q(video::encoding_framerate_to_rational(config.monitor), AVRational {fps, 1}) != 0)
            fields.emplace_back("encoder cadence");
        }
      }
      std::string reason {"Spaces RTSP media mismatch: "};
      for (const auto field : fields) {
        if (reason.back() != ' ') reason += ", ";
        reason += field;
      }
      if (fields.empty()) reason += "worker contract";
      reason += ". Use the launch resolution and whole FPS, H.264 SDR 4:2:0, intra refresh off, and stereo audio in 5 ms packets.";
      return reason;
    }

    std::int64_t bound_session_bitrate(
        std::int64_t requested_bitrate_kbps,
        std::size_t warp_factor,
        int session_bitrate_ceiling_kbps) {
      auto warped_bitrate_kbps = requested_bitrate_kbps;
      if (warp_factor >= 2) {
        const auto maximum = std::numeric_limits<std::int64_t>::max();
        warped_bitrate_kbps = requested_bitrate_kbps > maximum / static_cast<std::int64_t>(warp_factor) ?
          maximum : requested_bitrate_kbps * static_cast<std::int64_t>(warp_factor);
      }
      if (session_bitrate_ceiling_kbps > 0) {
        warped_bitrate_kbps = std::min(
          warped_bitrate_kbps,
          static_cast<std::int64_t>(session_bitrate_ceiling_kbps)
        );
      }
      return warped_bitrate_kbps;
    }

  }  // namespace

  session_bitrate_ceiling_t session_bitrate_ceiling(
      std::int64_t requested_kbps,
      bool pyrowave,
      std::optional<int> launch_target_kbps,
      const std::string &launch_target_source,
      int max_bitrate_kbps) {
    const std::string max_bitrate_source = max_bitrate_kbps > 0 ? "max_bitrate" : "";
    if (!pyrowave) {
      if (launch_target_kbps) {
        return {*launch_target_kbps, launch_target_source.empty() ? "launch_target" : launch_target_source};
      }
      return {max_bitrate_kbps, max_bitrate_source};
    }
    session_bitrate_ceiling_t ceiling {max_bitrate_kbps, max_bitrate_source};
    // A launch target that max_bitrate would cut to anyway is the same cap, not one set aside.
    const int effective_cap = max_bitrate_kbps > 0 ? max_bitrate_kbps : std::numeric_limits<int>::max();
    if (launch_target_kbps && *launch_target_kbps > 0 && *launch_target_kbps < requested_kbps &&
        *launch_target_kbps < effective_cap) {
      ceiling.set_aside_kbps = *launch_target_kbps;
      ceiling.set_aside_source = launch_target_source.empty() ? "launch_target" : launch_target_source;
    }
    return ceiling;
  }

  std::int64_t bound_session_request(
      stream_bitrate::request_t &request,
      std::int64_t client_kbps,
      std::size_t warp_factor,
      const session_bitrate_ceiling_t &ceiling) {
    request.client_kbps = client_kbps;
    request.warp_factor = warp_factor >= 2 ?
      static_cast<int>(std::min<std::size_t>(warp_factor, std::numeric_limits<int>::max())) : 1;
    const auto uncapped_kbps = bound_session_bitrate(client_kbps, warp_factor, 0);
    const auto bounded_kbps = bound_session_bitrate(client_kbps, warp_factor, ceiling.ceiling_kbps);
    if (bounded_kbps < uncapped_kbps) {
      request.cap_kbps = ceiling.ceiling_kbps;
      request.cap_source = ceiling.source;
    }
    if (ceiling.set_aside_kbps > 0) {
      request.set_aside_kbps = ceiling.set_aside_kbps;
      request.set_aside_source = ceiling.set_aside_source;
    }
    return bounded_kbps;
  }

  namespace {
    session_role_e merge_session_role(session_role_e current, bool watch_only) {
      if (current == session_role_e::controller || !watch_only) {
        return session_role_e::controller;
      }
      return session_role_e::viewer;
    }

    void accumulate_session_snapshot(
      session_snapshot_t &snapshot,
      bool requester_matches,
      bool watch_only
    ) {
      snapshot.viewer_count += watch_only ? 1 : 0;
      if (requester_matches) {
        snapshot.requester_role = merge_session_role(snapshot.requester_role, watch_only);
      }
    }

    std::string_view codec_name_for_video_format(int video_format) {
      switch (video_format) {
        case 1:
          return "hevc"sv;
        case 2:
          return "av1"sv;
        case video::VIDEO_FORMAT_PYROWAVE:
          return "pyrowave"sv;
        default:
          return "h264"sv;
      }
    }

    std::string format_profile_fps(int fps) {
      if (fps <= 0) {
        return "0"s;
      }
      if (fps % 1000 == 0) {
        return std::to_string(fps / 1000);
      }
      return std::format("{:.3f}", static_cast<double>(fps) / 1000.0);
    }

    std::string format_watch_profile(const launch_session_t &session) {
      return std::format("{}x{}@{} {} {}-bit {}kbps",
                         session.width,
                         session.height,
                         format_profile_fps(session.fps),
                         session.preferred_codec.value_or(std::string {codec_name_for_video_format(0)}),
                         session.enable_hdr ? 10 : 8,
                         session.target_bitrate_kbps.value_or(0));
    }

    std::optional<std::string> watch_profile_mismatch(const launch_session_t &session, const stream::config_t &config) {
      if (!session.watch_only) {
        return std::nullopt;
      }

      std::vector<std::string_view> mismatches;
      if (config.monitor.width != session.width || config.monitor.height != session.height) {
        mismatches.emplace_back("resolution");
      }
      if (config.monitor.encodingFramerate != session.fps) {
        mismatches.emplace_back("fps");
      }
      if (config.monitor.dynamicRange != (session.enable_hdr ? 1 : 0)) {
        mismatches.emplace_back("dynamic range");
      }
      // No bitrate: a watcher is sent the owner's encoded stream and takes its bitrate (see the
      // ANNOUNCE handler). Its own request comes from its own settings after the FEC, audio and
      // overhead adjustments, so it matched the owner's only when both devices were set alike.
      if (session.preferred_codec) {
        const auto requested_codec = codec_name_for_video_format(config.monitor.videoFormat);
        if (requested_codec != *session.preferred_codec) {
          mismatches.emplace_back("codec");
        }
      }

      if (mismatches.empty()) {
        return std::nullopt;
      }

      std::string mismatch_summary;
      for (std::size_t i = 0; i < mismatches.size(); ++i) {
        if (i != 0) {
          mismatch_summary += ", ";
        }
        mismatch_summary += mismatches[i];
      }

      return std::format("Watch profile mismatch ({}) for [{}]; active profile is {}",
                         mismatch_summary,
                         session.device_name,
                         format_watch_profile(session));
    }

    void request_abandoned_desktop_takeover_teardown(std::string session_token) {
      std::thread([session_token = std::move(session_token)]() {
        proc::proc.terminate_abandoned_desktop_takeover(session_token);
      }).detach();
    }

    void cancel_registered_multiseat_launch(
      const std::shared_ptr<launch_session_t> &launch
    ) {
#ifdef __linux__
      (void) multiseat::input::cancel_registered_moonlight_launch(launch);
#else
      (void) launch;
#endif
    }
  }  // namespace

#pragma pack(push, 1)

  struct encrypted_rtsp_header_t {
    // We set the MSB in encrypted RTSP messages to allow format-agnostic
    // parsing code to be able to tell encrypted from plaintext messages.
    static constexpr std::uint32_t ENCRYPTED_MESSAGE_TYPE_BIT = 0x80000000;

    uint8_t *payload() {
      return (uint8_t *) (this + 1);
    }

    std::uint32_t payload_length() {
      return util::endian::big<std::uint32_t>(typeAndLength) & ~ENCRYPTED_MESSAGE_TYPE_BIT;
    }

    bool is_encrypted() {
      return !!(util::endian::big<std::uint32_t>(typeAndLength) & ENCRYPTED_MESSAGE_TYPE_BIT);
    }

    // This field is the length of the payload + ENCRYPTED_MESSAGE_TYPE_BIT in big-endian
    std::uint32_t typeAndLength;

    // This field is the number used to initialize the bottom 4 bytes of the AES IV in big-endian
    std::uint32_t sequenceNumber;

    // This field is the AES GCM authentication tag
    std::uint8_t tag[16];
  };

#pragma pack(pop)

  class rtsp_server_t;

  using msg_t = util::safe_ptr<RTSP_MESSAGE, free_msg>;
  using cmd_func_t = std::function<void(rtsp_server_t *server, tcp::socket &, launch_session_t &, msg_t &&)>;

  void print_msg(PRTSP_MESSAGE msg);
  void cmd_not_found(tcp::socket &sock, launch_session_t &, msg_t &&req);
  void respond(tcp::socket &sock, launch_session_t &session, POPTION_ITEM options, int statuscode, const char *status_msg, int seqn, const std::string_view &payload);

  class socket_t: public std::enable_shared_from_this<socket_t> {
  public:
    socket_t(boost::asio::io_context &io_context, std::function<void(tcp::socket &sock, launch_session_t &, msg_t &&)> &&handle_data_fn):
        handle_data_fn {std::move(handle_data_fn)},
        sock {io_context} {
    }

    /**
     * @brief Queue an asynchronous read to begin the next message.
     */
    void read() {
      if (begin == std::end(msg_buf) || (session->rtsp_cipher && begin + sizeof(encrypted_rtsp_header_t) >= std::end(msg_buf))) {
        BOOST_LOG(error) << "RTSP: read(): Exceeded maximum rtsp packet size: "sv << msg_buf.size();

        respond(sock, *session, nullptr, 400, "BAD REQUEST", 0, {});

        boost::system::error_code ec;
        sock.close(ec);

        return;
      }

      if (session->rtsp_cipher) {
        // For encrypted RTSP, we will read the the entire header first
        boost::asio::async_read(sock, boost::asio::buffer(begin, sizeof(encrypted_rtsp_header_t)), boost::bind(&socket_t::handle_read_encrypted_header, shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
      } else {
        sock.async_read_some(
          boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
          boost::bind(
            &socket_t::handle_read_plaintext,
            shared_from_this(),
            boost::asio::placeholders::error,
            boost::asio::placeholders::bytes_transferred
          )
        );
      }
    }

    /**
     * @brief Handle the initial read of the header of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_encrypted_header(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted_header(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec || bytes < sizeof(encrypted_rtsp_header_t)) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Couldn't read from tcp socket: "sv << ec.message();

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      if (!header->is_encrypted()) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Rejecting unencrypted RTSP message"sv;

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      auto payload_length = header->payload_length();

      // Check if we have enough space to read this message
      if (socket->begin + sizeof(*header) + payload_length >= std::end(socket->msg_buf)) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted_header(): Exceeded maximum rtsp packet size: "sv << socket->msg_buf.size();

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      sock_close.disable();

      // Read the remainder of the header and full encrypted payload
      boost::asio::async_read(socket->sock, boost::asio::buffer(socket->begin + bytes, payload_length), boost::bind(&socket_t::handle_read_encrypted_message, socket->shared_from_this(), boost::asio::placeholders::error, boost::asio::placeholders::bytes_transferred));
    }

    /**
     * @brief Handle the final read of the content of an encrypted message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_encrypted_message(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_encrypted(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_encrypted_message(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      auto header = (encrypted_rtsp_header_t *) socket->begin;
      auto payload_length = header->payload_length();
      auto seq = util::endian::big<std::uint32_t>(header->sequenceNumber);

      if (ec || bytes < payload_length) {
        BOOST_LOG(error) << "RTSP: handle_read_encrypted(): Couldn't read from tcp socket: "sv << ec.message();

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RC' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // received from each client before the IV repeats.
      crypto::aes_t iv(12);
      std::copy_n((uint8_t *) &seq, sizeof(seq), std::begin(iv));
      iv[10] = 'C';  // Client originated
      iv[11] = 'R';  // RTSP

      std::vector<uint8_t> plaintext;
      if (socket->session->rtsp_cipher->decrypt(std::string_view {(const char *) header->tag, sizeof(header->tag) + bytes}, plaintext, &iv)) {
        BOOST_LOG(error) << "Failed to verify RTSP message tag"sv;

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      msg_t req {new msg_t::element_type {}};
      if (auto status = parseRtspMessage(req.get(), (char *) plaintext.data(), plaintext.size())) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      sock_close.disable();

      print_msg(req.get());

      socket->handle_data(std::move(req));
    }

    /**
     * @brief Queue an asynchronous read of the payload portion of a plaintext message.
     */
    void read_plaintext_payload() {
      if (begin == std::end(msg_buf)) {
        BOOST_LOG(error) << "RTSP: read_plaintext_payload(): Exceeded maximum rtsp packet size: "sv << msg_buf.size();

        respond(sock, *session, nullptr, 400, "BAD REQUEST", 0, {});

        boost::system::error_code ec;
        sock.close(ec);

        return;
      }

      sock.async_read_some(
        boost::asio::buffer(begin, (std::size_t) (std::end(msg_buf) - begin)),
        boost::bind(
          &socket_t::handle_plaintext_payload,
          shared_from_this(),
          boost::asio::placeholders::error,
          boost::asio::placeholders::bytes_transferred
        )
      );
    }

    /**
     * @brief Handle the read of the payload portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_plaintext_payload(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_plaintext_payload(): Handle read of size: "sv << bytes << " bytes"sv;

      auto sock_close = util::fail_guard([&socket]() {
        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't close tcp socket: "sv << ec.message();
        }
      });

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_plaintext_payload(): Couldn't read from tcp socket: "sv << ec.message();

        return;
      }

      auto end = socket->begin + bytes;
      msg_t req {new msg_t::element_type {}};
      if (auto status = parseRtspMessage(req.get(), socket->msg_buf.data(), (std::size_t) (end - socket->msg_buf.data()))) {
        BOOST_LOG(error) << "Malformed RTSP message: ["sv << status << ']';

        respond(socket->sock, *socket->session, nullptr, 400, "BAD REQUEST", 0, {});
        return;
      }

      sock_close.disable();

      auto fg = util::fail_guard([&socket]() {
        socket->read_plaintext_payload();
      });

      // If content_length > bytes read, then we need to store current data read,
      // to be appended by the next read.
      const auto declared = find_content_length(req->options);
      if (declared.content != nullptr) {
        BOOST_LOG(debug) << "Found Content-Length: "sv << declared.content << " bytes"sv;
      }
      auto content_length = declared.length;

      if (end - socket->crlf >= content_length) {
        if (end - socket->crlf > content_length) {
          BOOST_LOG(warning) << "(end - socket->crlf) > content_length -- "sv << (std::size_t) (end - socket->crlf) << " > "sv << content_length;
        }

        fg.disable();
        print_msg(req.get());

        socket->handle_data(std::move(req));
      }

      socket->begin = end;
    }

    /**
     * @brief Handle the read of the header portion of a plaintext message.
     * @param socket The socket the message was received on.
     * @param ec The error code of the read operation.
     * @param bytes The number of bytes read.
     */
    static void handle_read_plaintext(std::shared_ptr<socket_t> &socket, const boost::system::error_code &ec, std::size_t bytes) {
      BOOST_LOG(debug) << "handle_read_plaintext(): Handle read of size: "sv << bytes << " bytes"sv;

      if (ec) {
        BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't read from tcp socket: "sv << ec.message();

        boost::system::error_code ec;
        socket->sock.close(ec);

        if (ec) {
          BOOST_LOG(error) << "RTSP: handle_read_plaintext(): Couldn't close tcp socket: "sv << ec.message();
        }

        return;
      }

      auto fg = util::fail_guard([&socket]() {
        socket->read();
      });

      auto begin = std::max(socket->begin - 4, socket->begin);
      auto buf_size = bytes + (begin - socket->begin);
      auto end = begin + buf_size;

      constexpr auto needle = "\r\n\r\n"sv;

      auto it = std::search(begin, begin + buf_size, std::begin(needle), std::end(needle));
      if (it == end) {
        socket->begin = end;

        return;
      }

      // Emulate read completion for payload data
      socket->begin = it + needle.size();
      socket->crlf = socket->begin;
      buf_size = end - socket->begin;

      fg.disable();
      handle_plaintext_payload(socket, ec, buf_size);
    }

    void handle_data(msg_t &&req) {
      handle_data_fn(sock, *session, std::move(req));
    }

    std::function<void(tcp::socket &sock, launch_session_t &, msg_t &&)> handle_data_fn;

    tcp::socket sock;

    std::array<char, 2048> msg_buf;

    char *crlf;
    char *begin = msg_buf.data();

    std::shared_ptr<launch_session_t> session;
  };

#ifdef POLARIS_TESTS
  std::optional<std::string> watch_profile_mismatch_for_tests(const launch_session_t &session, const stream::config_t &config) {
    return watch_profile_mismatch(session, config);
  }

  bool worker_media_matches_launch_for_tests(const launch_session_t &launch, const stream::config_t &config) {
    return worker_media_matches_launch(launch, config);
  }

  std::optional<std::string> worker_media_mismatch_for_tests(const launch_session_t &launch, const stream::config_t &config) {
    return worker_media_mismatch(launch, config);
  }

  std::int64_t bound_session_bitrate_for_tests(
      std::int64_t requested_bitrate_kbps,
      std::size_t warp_factor,
      int session_bitrate_ceiling_kbps) {
    return bound_session_bitrate(
      requested_bitrate_kbps,
      warp_factor,
      session_bitrate_ceiling_kbps
    );
  }

  std::atomic_uint cleanup_call_counter_for_tests {0};
  std::function<void()> cleanup_unlocked_probe_for_tests;
  std::function<void()> cleanup_session_probe_for_tests;
#endif

  class rtsp_server_t {
  public:
    ~rtsp_server_t() {
      clear();
    }

    int bind(net::af_e af, std::uint16_t port, boost::system::error_code &ec) {
      acceptor.open(af == net::IPV4 ? tcp::v4() : tcp::v6(), ec);
      if (ec) {
        return -1;
      }

      acceptor.set_option(boost::asio::socket_base::reuse_address {true});

      acceptor.bind(tcp::endpoint(af == net::IPV4 ? tcp::v4() : tcp::v6(), port), ec);
      if (ec) {
        return -1;
      }

      acceptor.listen(4096, ec);
      if (ec) {
        return -1;
      }

      next_socket = std::make_shared<socket_t>(io_context, [this](tcp::socket &sock, launch_session_t &session, msg_t &&msg) {
        handle_msg(sock, session, std::move(msg));
      });

      acceptor.async_accept(next_socket->sock, [this](const auto &ec) {
        handle_accept(ec);
      });

      return 0;
    }

    bool control_command_admissible(const launch_session_t &session) {
      if (!session.accepts_control_connection()) {
        return false;
      }
      if (session.is_pending_or_handoff()) {
        return true;
      }
      if (session.session_token.empty()) {
        return false;
      }

      auto lg = _session_slots.lock();
      return std::any_of(_session_slots->begin(), _session_slots->end(), [&session](const auto &slot) {
        return slot &&
               stream::session::state(*slot) != stream::session::state_e::STOPPING &&
               stream::session::launch_session_id(*slot) == session.id &&
               stream::session::session_token(*slot) == session.session_token;
      });
    }

    template<class Dispatch, class Reject>
    bool dispatch_control_command(
      launch_session_t &session,
      Dispatch &&on_dispatch,
      Reject &&on_reject
    ) {
      if (!control_command_admissible(session)) {
        std::forward<Reject>(on_reject)();
        return false;
      }

      std::forward<Dispatch>(on_dispatch)();
      return true;
    }

    void handle_msg(tcp::socket &sock, launch_session_t &session, msg_t &&req) {
      if (!dispatch_control_command(
            session,
            [&]() {
              auto command = dispatch_command(*req);
              auto func = command.empty() ? std::end(_map_cmd_cb) : _map_cmd_cb.find(command);
              if (func != std::end(_map_cmd_cb)) {
                func->second(this, sock, session, std::move(req));
              } else {
                cmd_not_found(sock, session, std::move(req));
              }
            },
            [&sock]() {
              BOOST_LOG(debug) << "Rejecting RTSP command for an inadmissible launch session"sv;
              boost::system::error_code ec;
              sock.close(ec);
            }
          )) {
        return;
      }

      boost::system::error_code ec;
      sock.shutdown(boost::asio::socket_base::shutdown_type::shutdown_both, ec);
    }

    void handle_accept(const boost::system::error_code &ec) {
      if (ec) {
        // Service stop/restart cancels the acceptor — expected, not a fault.
        if (ec == boost::asio::error::operation_aborted ||
            ec == boost::system::errc::operation_canceled) {
          BOOST_LOG(info) << "RTSP acceptor stopped: "sv << ec.message();
        } else {
          BOOST_LOG(error) << "Couldn't accept incoming connections: "sv << ec.message();
        }

        // Stop server
        clear();
        return;
      }

      auto socket = std::move(next_socket);

      auto launch_session {launch_event.view(0s)};
      if (launch_session && control_command_admissible(*launch_session)) {
        // Associate the current RTSP session with this socket and start reading
        socket->session = launch_session;
        socket->read();
      } else {
        // This can happen due to normal things like port scanning, so let's not make these visible by default
        BOOST_LOG(debug) << "No admissible launch session for incoming RTSP connection"sv;

        // If there is no admissible launch session, close the connection immediately
        boost::system::error_code ec;
        socket->sock.close(ec);
      }

      // Queue another asynchronous accept for the next incoming connection
      next_socket = std::make_shared<socket_t>(io_context, [this](tcp::socket &sock, launch_session_t &session, msg_t &&msg) {
        handle_msg(sock, session, std::move(msg));
      });
      acceptor.async_accept(next_socket->sock, [this](const auto &ec) {
        handle_accept(ec);
      });
    }

    void map(const std::string_view &type, cmd_func_t cb) {
      _map_cmd_cb.emplace(type, std::move(cb));
    }

    /**
     * @brief Launch a new streaming session.
     * @note If the client does not begin streaming within the ping_timeout,
     *       the session will be discarded.
     * @param launch_session Streaming session information.
     */
    bool expire_pending_launch(uint32_t launch_session_id, std::uint64_t timer_generation) {
      bool cancelled = false;
      std::shared_ptr<launch_session_t> discarded;
      {
        std::lock_guard timer_lock(_launch_timer_mutex);
        if (_raised_timer_generation.load() != timer_generation) {
          return false;
        }

        auto pending = launch_event.view(0s);
        if (!pending || pending->id != launch_session_id) {
          return false;
        }

        cancelled = pending->cancel_for_timeout();
        discarded = launch_event.pop_if([launch_session_id](const auto &candidate) {
          return candidate && candidate->id == launch_session_id;
        });
      }
      if (cancelled && discarded) {
        BOOST_LOG(debug) << "Event timeout: "sv << discarded->unique_id;
        cancel_registered_multiseat_launch(discarded);
      }
      return cancelled && static_cast<bool>(discarded);
    }

    std::shared_ptr<launch_session_t> take_pending_client(std::string_view unique_id, std::string_view token = {}) {
      std::shared_ptr<launch_session_t> discarded;
      {
        std::lock_guard timer_lock(_launch_timer_mutex);
        const auto pending = launch_event.view(0s);
        if (!pending || pending->unique_id != unique_id || !pending->is_pending_or_handoff() ||
            (!token.empty() && pending->session_token != token)) {
          return {};
        }
        pending->cancel();
        ++_raised_timer_generation;
        raised_timer.cancel();
        discarded = launch_event.pop_if([&](const auto &candidate) { return candidate == pending; });
      }
      return discarded;
    }

    std::uint64_t launch_timer_generation() const {
      return _raised_timer_generation.load();
    }

    bool session_raise(std::shared_ptr<launch_session_t> launch_session) {
      std::lock_guard timer_lock(_launch_timer_mutex);
      if (launch_session->is_cancelled()) {
        return false;
      }
      const auto launch_session_id = launch_session->id;
      const auto launch_session_token = launch_session->session_token;
      if (!launch_event.raise_if_empty(std::move(launch_session))) {
        return false;
      }

      const auto timer_generation = ++_raised_timer_generation;
      raised_timer.cancel();
      raised_timer.expires_after(config::stream.ping_timeout);
      raised_timer.async_wait([this, launch_session_id, launch_session_token, timer_generation](const boost::system::error_code &ec) {
        if (!ec && expire_pending_launch(launch_session_id, timer_generation)) {
          // expire_pending_launch() has released the RTSP timer lock before
          // process teardown begins. The process-side token and RTSP snapshot
          // checks prevent this stale timer from touching a replacement launch.
          request_abandoned_desktop_takeover_teardown(launch_session_token);
        }
      });
      return true;
    }

    /**
     * @brief Clear state for the oldest launch session.
     * @param launch_session_id The ID of the session to clear.
     */
    void session_clear(uint32_t launch_session_id) {
      std::lock_guard timer_lock(_launch_timer_mutex);
      // We currently only support a single pending RTSP session,
      // so the ID should always match the one for that session.
      auto launch_session = launch_event.view(0s);
      if (launch_session) {
        if (launch_session->id != launch_session_id) {
          BOOST_LOG(error) << "Attempted to clear unexpected session: "sv << launch_session_id << " vs "sv << launch_session->id;
        } else {
          ++_raised_timer_generation;
          raised_timer.cancel();
          launch_event.pop();
        }
      }
    }

    std::shared_ptr<launch_session_t> cancel_session(
      uint32_t launch_session_id,
      std::optional<std::uint64_t> lifecycle_generation = std::nullopt
    ) {
      std::lock_guard timer_lock(_launch_timer_mutex);
      auto launch_session = launch_event.view(0s);
      if (!launch_session || launch_session->id != launch_session_id ||
          (lifecycle_generation &&
           launch_session->lifecycle_generation != lifecycle_generation)) {
        return {};
      }

      ++_raised_timer_generation;
      raised_timer.cancel();
      launch_session->cancel();
      return launch_event.pop_if([&launch_session](const auto &candidate) {
        return candidate == launch_session;
      });
    }

    void cancel_pending_session() {
      std::shared_ptr<launch_session_t> launch_session;
      {
        std::lock_guard timer_lock(_launch_timer_mutex);
        ++_raised_timer_generation;
        raised_timer.cancel();
        launch_session = launch_event.pop(0s);
        if (launch_session) {
          launch_session->cancel();
        }
      }
      if (launch_session) {
        cancel_registered_multiseat_launch(launch_session);
      }
    }

    /**
     * @brief Get the number of active sessions.
     * @return Count of active sessions.
     */
    int session_count() {
      auto lg = _session_slots.lock();
      return _session_slots->size();
    }

    int viewer_count() {
      auto lg = _session_slots.lock();
      return std::count_if(_session_slots->begin(), _session_slots->end(), [](const auto &slot) {
        return slot && stream::session::is_watch_only(*slot);
      });
    }

    safe::event_t<std::shared_ptr<launch_session_t>> launch_event;

    /**
     * @brief Clear launch sessions.
     * @param all If true, clear all sessions. Otherwise, only clear timed out and stopped sessions.
     * @examples
     * clear(false);
     * @examples_end
     */
    void clear(bool all = true, const std::function<bool(const stream::session_t &)> &matches = {}) {
#ifdef POLARIS_TESTS
      ++cleanup_call_counter_for_tests;
#endif
      std::vector<std::shared_ptr<stream::session_t>> sessions_to_join;
      {
        auto lg = _session_slots.lock();
        for (auto i = _session_slots->begin(); i != _session_slots->end();) {
          const auto &slot = *i;
          if (slot && (all || stream::session::state(*slot) == stream::session::state_e::STOPPING) &&
              (!matches || matches(*slot))) {
            sessions_to_join.emplace_back(slot);
            i = _session_slots->erase(i);
          } else {
            ++i;
          }
        }
      }
#ifdef POLARIS_TESTS
      if (cleanup_unlocked_probe_for_tests) {
        cleanup_unlocked_probe_for_tests();
      }
#endif
      // Request termination for every live session before joining. The control
      // thread owns encryption and ENet and acknowledges its final use before
      // join allows session destruction. Probe paths still bypass join.
      for (auto &slot : sessions_to_join) {
#ifdef POLARIS_TESTS
        if (cleanup_session_probe_for_tests) {
          cleanup_session_probe_for_tests();
          continue;
        }
#endif
        stream::session::graceful_stop(*slot);
      }
      for (auto &slot : sessions_to_join) {
#ifdef POLARIS_TESTS
        if (cleanup_session_probe_for_tests) {
          continue;
        }
#endif
        stream::session::join(*slot);
      }
    }

    void terminate_owned_host_sessions(std::string_view unique_id, std::string_view token,
                                       std::uint64_t lifecycle_generation) {
      if (unique_id.empty() || token.empty()) return;
      std::shared_ptr<launch_session_t> discarded;
      {
        std::lock_guard timer_lock(_launch_timer_mutex);
        const auto pending = launch_event.view(0s);
        if (pending && !pending->worker_connection_requirement()->load() &&
            pending->unique_id == unique_id && pending->session_token == token &&
            pending->lifecycle_generation == lifecycle_generation && pending->is_pending_or_handoff()) {
          pending->cancel();
          ++_raised_timer_generation;
          raised_timer.cancel();
          discarded = launch_event.pop_if([&](const auto &candidate) { return candidate == pending; });
        }
      }
      if (discarded) cancel_registered_multiseat_launch(discarded);
      clear(true, [&](const stream::session_t &session) {
        return stream::session::uses_host_process(session) &&
          stream::session::uuid_match(session, unique_id) && stream::session::session_token(session) == token &&
          stream::session::launch_lifecycle_generation(session) == lifecycle_generation;
      });
    }

    /**
     * @brief Removes the provided session from the set of sessions.
     * @param session The session to remove.
     */
    void remove(const std::shared_ptr<stream::session_t> &session) {
      auto lg = _session_slots.lock();
      _session_slots->erase(session);
    }

    /**
     * @brief Inserts the provided session into the set of sessions.
     * @param session The session to insert.
     */
    enum class insert_start_result_e {
      started,
      cancelled,
      failed,
    };

    insert_start_result_e insert_and_start_if_not_cancelled(
      const std::shared_ptr<stream::session_t> &session,
      launch_session_t &launch_session,
      const std::string &remote_address
#ifdef POLARIS_TESTS
      , const std::function<void()> &after_insert = {}
      , const std::function<int()> &start_override = {}
#endif
    ) {
      const bool worker_owned = launch_session.worker_connection_requirement()->load();
      if (!launch_session.lifecycle_generation ||
          (!worker_owned && !proc::proc.try_begin_rtsp_setup(*launch_session.lifecycle_generation))) {
        launch_session.cancel();
        return insert_start_result_e::cancelled;
      }
      auto finish_rtsp_setup = util::fail_guard([worker_owned]() {
        if (!worker_owned) proc::proc.finish_rtsp_setup();
      });

      if (!launch_session.try_begin_setup_handoff()) {
        return insert_start_result_e::cancelled;
      }

      auto lg = _session_slots.lock();
      _session_slots->emplace(session);
#ifdef POLARIS_TESTS
      if (after_insert) {
        after_insert();
      }
#endif
      if (!launch_session.commit_setup_start()) {
        _session_slots->erase(session);
        return insert_start_result_e::cancelled;
      }
      int start_result;
#ifdef POLARIS_TESTS
      if (start_override) {
        start_result = start_override();
      } else
#endif
      {
        start_result = stream::session::start(*session, remote_address);
      }
      if (start_result) {
        launch_session.cancel();
        _session_slots->erase(session);
        return insert_start_result_e::failed;
      }
      BOOST_LOG(info) << "New streaming session started [active sessions: "sv << _session_slots->size() << ']';
      return insert_start_result_e::started;
    }

#ifdef POLARIS_TESTS
    int run_setup_insert_for_tests(
      const std::shared_ptr<stream::session_t> &session,
      launch_session_t &launch_session,
      bool cancel_after_insert,
      int start_result
    ) {
      return static_cast<int>(insert_and_start_if_not_cancelled(
        session,
        launch_session,
        "127.0.0.1",
        [&launch_session, cancel_after_insert]() {
          if (cancel_after_insert) {
            launch_session.cancel();
          }
        },
        [start_result]() {
          return start_result;
        }
      ));
    }

    void add_session_for_tests(const std::shared_ptr<stream::session_t> &session) {
      auto lg = _session_slots.lock();
      _session_slots->emplace(session);
    }
#endif

    /**
     * @brief Runs an iteration of the RTSP server loop
     */
    void iterate() {
      // If we have a session, we will return to the server loop every
      // 500ms to allow session cleanup to happen.
      if (session_count() > 0) {
        io_context.run_one_for(500ms);
      } else {
        io_context.run_one();
      }
    }

    /**
     * @brief Stop the RTSP server.
     */
    void stop() {
      acceptor.close();
      io_context.stop();
      clear();
    }

    std::shared_ptr<stream::session_t>
    find_session(const std::string_view& uuid) {
      auto lg = _session_slots.lock();

      for (auto &slot : *_session_slots) {
        if (slot && stream::session::uuid_match(*slot, uuid)) {
          return slot;
        }
      }

      return nullptr;
    }

    session_snapshot_t session_snapshot(const std::string_view& uuid) {
      session_snapshot_t snapshot;
      auto lg = _session_slots.lock();

      for (auto &slot : *_session_slots) {
        if (!slot || stream::session::state(*slot) == stream::session::state_e::STOPPING) {
          continue;
        }
        ++snapshot.active_sessions;
        const bool watch_only = stream::session::is_watch_only(*slot);
        const bool requester_matches = stream::session::uuid_match(*slot, uuid);
        accumulate_session_snapshot(snapshot, requester_matches, watch_only);
        if (requester_matches) {
          snapshot.requester_session_tokens.emplace_back(stream::session::session_token(*slot));
        }
      }

      auto pending = launch_event.view(0s);
      if (pending && pending->is_pending_or_handoff()) {
        snapshot.pending_sessions = 1;
        if (pending->unique_id == uuid) {
          snapshot.requester_role = merge_session_role(snapshot.requester_role, pending->watch_only);
          snapshot.requester_session_tokens.emplace_back(pending->session_token);
        }
      }

      return snapshot;
    }

    /// For every stream that captures on this host and has not stopped, whether it is PyroWave.
    std::vector<bool> host_capture_pyrowave_flags() {
      std::vector<bool> flags;
      auto lg = _session_slots.lock();
      for (auto &slot : *_session_slots) {
        if (!slot || !stream::session::uses_host_process(*slot) ||
            stream::session::state(*slot) == stream::session::state_e::STOPPED) {
          continue;
        }
        flags.push_back(stream::session::profile(*slot).video_format == video::VIDEO_FORMAT_PYROWAVE);
      }
      return flags;
    }

    std::list<std::string>
    get_all_session_uuids() {
      std::list<std::string> uuids;
      auto lg = _session_slots.lock();
      for (auto &slot : *_session_slots) {
        if (slot) {
          uuids.push_back(stream::session::uuid(*slot));
        }
      }
      return uuids;
    }

  private:
    std::unordered_map<std::string_view, cmd_func_t> _map_cmd_cb;

    sync_util::sync_t<std::set<std::shared_ptr<stream::session_t>>> _session_slots;

    boost::asio::io_context io_context;
    tcp::acceptor acceptor {io_context};
    boost::asio::steady_timer raised_timer {io_context};
    std::mutex _launch_timer_mutex;
    std::atomic<std::uint64_t> _raised_timer_generation {0};

    std::shared_ptr<socket_t> next_socket;
  };

  rtsp_server_t server {};

  bool launch_session_raise(std::shared_ptr<launch_session_t> launch_session) {
    auto retained_launch = launch_session;
    const auto raised = server.session_raise(std::move(launch_session));
    if (!raised && retained_launch) {
      retained_launch->cancel();
      cancel_registered_multiseat_launch(retained_launch);
    }
    return raised;
  }

  void launch_session_clear(uint32_t launch_session_id) {
    server.session_clear(launch_session_id);
  }

  void cancel_pending_launch_for_client(std::string_view unique_id, std::string_view token) {
    finish_cancelled_launch(take_pending_launch_for_client(unique_id, token));
  }

  std::shared_ptr<launch_session_t> take_pending_launch_for_client(std::string_view unique_id, std::string_view token) {
#ifdef __linux__
    if (auto service = multiseat::profile_service_for(unique_id)) (void) service->cancel_client(unique_id, token);
#endif
    return server.take_pending_client(unique_id, token);
  }

  void finish_cancelled_launch(const std::shared_ptr<launch_session_t> &launch) {
    if (launch) {
      cancel_registered_multiseat_launch(launch);
    }
  }

  void launch_session_finish(
    uint32_t launch_session_id,
    std::uint64_t lifecycle_generation
  ) {
    auto launch = server.cancel_session(
      launch_session_id,
      lifecycle_generation
    );
    if (launch) {
      cancel_registered_multiseat_launch(launch);
      return;
    }
#ifdef __linux__
    (void) multiseat::input::finish_registered_moonlight_stream({
      .launch_session_id = launch_session_id,
      .lifecycle_generation = lifecycle_generation,
    });
#endif
  }

  int session_count() {
    // Ensure session_count is up-to-date
    server.clear(false);

    return server.session_count();
  }

  int viewer_count() {
    server.clear(false);
    return server.viewer_count();
  }

  std::shared_ptr<stream::session_t> find_session(const std::string_view& uuid) {
    return server.find_session(uuid);
  }

  session_snapshot_t session_snapshot(const std::string_view& uuid) {
    return server.session_snapshot(uuid);
  }

#ifdef POLARIS_TESTS
  session_role_e merge_session_role_for_tests(session_role_e current, bool watch_only) {
    return merge_session_role(current, watch_only);
  }

  void accumulate_session_snapshot_for_tests(
    session_snapshot_t &snapshot,
    bool requester_matches,
    bool watch_only
  ) {
    accumulate_session_snapshot(snapshot, requester_matches, watch_only);
  }

  std::uint64_t launch_timer_generation_for_tests() {
    return server.launch_timer_generation();
  }

  bool expire_pending_launch_for_tests(uint32_t launch_session_id, std::uint64_t timer_generation) {
    return server.expire_pending_launch(launch_session_id, timer_generation);
  }

  bool control_command_admissible_for_tests(const launch_session_t &launch_session) {
    return server.control_command_admissible(launch_session);
  }

  bool dispatch_control_command_for_tests(
    launch_session_t &launch_session,
    std::function<void()> on_dispatch,
    std::function<void()> on_reject
  ) {
    return server.dispatch_control_command(
      launch_session,
      std::move(on_dispatch),
      std::move(on_reject)
    );
  }

  void reset_cleanup_call_count_for_tests() {
    cleanup_call_counter_for_tests.store(0);
  }

  unsigned cleanup_call_count_for_tests() {
    return cleanup_call_counter_for_tests.load();
  }

  void set_cleanup_unlocked_probe_for_tests(std::function<void()> probe) {
    cleanup_unlocked_probe_for_tests = std::move(probe);
  }

  void set_cleanup_session_probe_for_tests(std::function<void()> probe) {
    cleanup_session_probe_for_tests = std::move(probe);
  }

  void run_cleanup_for_tests() {
    server.clear(false);
  }

  setup_insert_result_e run_setup_insert_for_tests(
    launch_session_t &launch_session,
    bool cancel_after_insert,
    int start_result
  ) {
    if (launch_session.iv.size() < sizeof(std::uint32_t)) {
      launch_session.iv.resize(16);
    }
    if (launch_session.gcm_key.empty()) {
      launch_session.gcm_key.resize(16);
    }
    stream::config_t config {};
    auto session = stream::session::alloc(config, launch_session);
    return static_cast<setup_insert_result_e>(server.run_setup_insert_for_tests(
      session,
      launch_session,
      cancel_after_insert,
      start_result
    ));
  }

  void add_session_for_tests(launch_session_t &launch_session, bool stopping) {
    add_session_for_tests(launch_session, stopping, 0);
  }

  void add_session_for_tests(launch_session_t &launch_session, bool stopping, int video_format) {
    if (launch_session.iv.size() < sizeof(std::uint32_t)) {
      launch_session.iv.resize(16);
    }
    if (launch_session.gcm_key.empty()) {
      launch_session.gcm_key.resize(16);
    }
    stream::config_t config {};
    config.monitor.videoFormat = video_format;
    auto session = stream::session::alloc(config, launch_session);
    stream::session::set_state_for_tests(
      *session,
      stopping ? stream::session::state_e::STOPPING : stream::session::state_e::RUNNING
    );
    server.add_session_for_tests(session);
  }
#endif

  std::list<std::string> get_all_session_uuids() {
    return server.get_all_session_uuids();
  }

  std::optional<launch_failure::record_t> capture_in_use_refusal(bool incoming_pyrowave) {
    if (pyrowave_availability::shares_capture(incoming_pyrowave, server.host_capture_pyrowave_flags())) {
      return std::nullopt;
    }
    return pyrowave_availability::capture_in_use_refusal(incoming_pyrowave);
  }

  void terminate_sessions() {
    server.cancel_pending_session();
    server.clear(true);
  }

  void terminate_owned_host_sessions(std::string_view unique_id, std::string_view token,
                                    std::uint64_t lifecycle_generation) {
    server.terminate_owned_host_sessions(unique_id, token, lifecycle_generation);
  }

  int send(tcp::socket &sock, const std::string_view &sv) {
    std::size_t bytes_send = 0;

    while (bytes_send != sv.size()) {
      boost::system::error_code ec;
      bytes_send += sock.send(boost::asio::buffer(sv.substr(bytes_send)), 0, ec);

      if (ec) {
        BOOST_LOG(error) << "RTSP: Couldn't send data over tcp socket: "sv << ec.message();
        return -1;
      }
    }

    return 0;
  }

  void respond(tcp::socket &sock, launch_session_t &session, msg_t &resp) {
    auto payload = std::make_pair(resp->payload, resp->payloadLength);

    // Restore response message for proper destruction
    auto lg = util::fail_guard([&]() {
      resp->payload = payload.first;
      resp->payloadLength = payload.second;
    });

    resp->payload = nullptr;
    resp->payloadLength = 0;

    int serialized_len;
    util::c_ptr<char> raw_resp {serializeRtspMessage(resp.get(), &serialized_len)};
    BOOST_LOG(debug)
      << "---Begin Response---"sv << std::endl
      << std::string_view {raw_resp.get(), (std::size_t) serialized_len} << std::endl
      << std::string_view {payload.first, (std::size_t) payload.second} << std::endl
      << "---End Response---"sv << std::endl;

    // Encrypt the RTSP message if encryption is enabled
    if (session.rtsp_cipher) {
      // We use the deterministic IV construction algorithm specified in NIST SP 800-38D
      // Section 8.2.1. The sequence number is our "invocation" field and the 'RH' in the
      // high bytes is the "fixed" field. Because each client provides their own unique
      // key, our values in the fixed field need only uniquely identify each independent
      // use of the client's key with AES-GCM in our code.
      //
      // The sequence number is 32 bits long which allows for 2^32 RTSP messages to be
      // sent to each client before the IV repeats.
      crypto::aes_t iv(12);
      session.rtsp_iv_counter++;
      std::copy_n((uint8_t *) &session.rtsp_iv_counter, sizeof(session.rtsp_iv_counter), std::begin(iv));
      iv[10] = 'H';  // Host originated
      iv[11] = 'R';  // RTSP

      // Allocate the message with an empty header and reserved space for the payload
      auto payload_length = serialized_len + payload.second;
      std::vector<uint8_t> message(sizeof(encrypted_rtsp_header_t));
      message.reserve(message.size() + payload_length);

      // Copy the complete plaintext into the message
      std::copy_n(raw_resp.get(), serialized_len, std::back_inserter(message));
      std::copy_n(payload.first, payload.second, std::back_inserter(message));

      // Initialize the message header
      auto header = (encrypted_rtsp_header_t *) message.data();
      header->typeAndLength = util::endian::big<std::uint32_t>(encrypted_rtsp_header_t::ENCRYPTED_MESSAGE_TYPE_BIT + payload_length);
      header->sequenceNumber = util::endian::big<std::uint32_t>(session.rtsp_iv_counter);

      // Encrypt the RTSP message in place
      session.rtsp_cipher->encrypt(std::string_view {(const char *) header->payload(), (std::size_t) payload_length}, header->tag, &iv);

      // Send the full encrypted message
      send(sock, std::string_view {(char *) message.data(), message.size()});
    } else {
      std::string_view tmp_resp {raw_resp.get(), (size_t) serialized_len};

      // Send the plaintext RTSP message header
      if (send(sock, tmp_resp)) {
        return;
      }

      // Send the plaintext RTSP message payload (if present)
      send(sock, std::string_view {payload.first, (std::size_t) payload.second});
    }
  }

  void respond(tcp::socket &sock, launch_session_t &session, POPTION_ITEM options, int statuscode, const char *status_msg, int seqn, const std::string_view &payload) {
    msg_t resp {new msg_t::element_type};
    createRtspResponse(resp.get(), nullptr, 0, const_cast<char *>("RTSP/1.0"), statuscode, const_cast<char *>(status_msg), seqn, options, const_cast<char *>(payload.data()), (int) payload.size());

    respond(sock, session, resp);
  }

  void cmd_announce(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req);
  void cmd_describe(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req);

#ifdef POLARIS_TESTS
  static std::string exchange_for_tests(launch_session_t &session, std::string raw, const cmd_func_t &handler) {
    msg_t req {new msg_t::element_type {}};
    if (parseRtspMessage(req.get(), raw.data(), raw.size())) return {};
    boost::asio::io_context io;
    tcp::acceptor acceptor {io, tcp::endpoint {boost::asio::ip::address_v4::loopback(), 0}};
    tcp::socket client {io};
    tcp::socket server_side {io};
    client.connect(acceptor.local_endpoint());
    acceptor.accept(server_side);
    handler(&server, server_side, session, std::move(req));
    boost::asio::streambuf reply;
    boost::system::error_code ec;
    server_side.shutdown(tcp::socket::shutdown_send, ec);
    boost::asio::read(client, reply, ec);
    std::ostringstream out;
    out << &reply;
    return out.str();
  }

  std::string describe_for_tests(launch_session_t &session) {
    return exchange_for_tests(session, "DESCRIBE rtsp://127.0.0.1/ RTSP/1.0\r\nCSeq: 1\r\n\r\n", cmd_describe);
  }

  int announce_for_tests(launch_session_t &session, const std::string &sdp, std::string *reason) {
    auto raw = "ANNOUNCE streamid=control/13/0 RTSP/1.0\r\nCSeq: 7\r\nContent-type: application/sdp\r\n"
               "Content-length: " + std::to_string(sdp.size()) + "\r\n\r\n" + sdp;
    std::istringstream in {exchange_for_tests(session, std::move(raw), cmd_announce)};
    std::string protocol;
    int status = -1;
    in >> protocol >> status;
    if (reason && in) {
      in.get();  // Space between the status code and the reason phrase.
      std::getline(in, *reason, '\r');
    }
    return status;
  }
#endif

  void cmd_not_found(tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    respond(sock, session, nullptr, 404, "NOT FOUND", req->sequenceNumber, {});
  }

  void cmd_option(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

  int launch_session_t::refuse_declared_pyrowave_hdr(bool requested_hdr) const {
    if (!requested_hdr || requested_video_codec != "pyrowave" || input_only || watch_only ||
        pyrowave_sdr_source == pyrowave_availability::sdr_source_e::none) {
      return 0;
    }
    return launch_failure::refuse(503, "pyrowave_hdr_capture_unavailable",
      std::string {pyrowave_availability::sdr_source_message(pyrowave_sdr_source)},
      "Turn off HDR for this stream or choose a route that can capture HDR10.");
  }

  std::uint32_t session_feature_flags(const launch_session_t &launch, std::uint32_t host_flags) {
    // A host tablet device does not imply support in the admitted compositor.
    // Use the frozen effective route, not current backend health at DESCRIBE.
    // Controller touch uses the allocated gamepad directly and remains available.
    return launch.worker_connection_requirement()->load() || !launch.input_capabilities.native_pen_touch ?
      host_flags & ~platf::platform_caps::pen_touch : host_flags;
  }

  void cmd_describe(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    std::stringstream ss;

    // Tell the client about our supported features
    ss << "a=x-ss-general.featureFlags:" << session_feature_flags(session, platf::get_capabilities()) << std::endl;

    // Always request new control stream encryption if the client supports it
    uint32_t encryption_flags_supported = SS_ENC_CONTROL_V2 | SS_ENC_AUDIO;
    uint32_t encryption_flags_requested = SS_ENC_CONTROL_V2;

    // Determine the encryption desired for this remote endpoint
    auto encryption_mode = net::encryption_mode_for_address(sock.remote_endpoint().address());
    if (encryption_mode != config::ENCRYPTION_MODE_NEVER) {
      // Advertise support for video encryption if it's not disabled
      encryption_flags_supported |= SS_ENC_VIDEO;

      // If it's mandatory, also request it to enable use if the client
      // didn't explicitly opt in, but it otherwise has support.
      if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY) {
        encryption_flags_requested |= SS_ENC_VIDEO | SS_ENC_AUDIO;
      }
    }

    // Report supported and required encryption flags
    ss << "a=x-ss-general.encryptionSupported:" << encryption_flags_supported << std::endl;
    ss << "a=x-ss-general.encryptionRequested:" << encryption_flags_requested << std::endl;
    const bool reception_offered = (encryption_flags_supported & SS_ENC_CONTROL_V2) != 0;
    session.packet_reception_feedback_offered.store(reception_offered);
    if (reception_offered) {
      ss << "a=" << stream_native_reception::offer_attribute << ":1" << std::endl;
    }

    const bool worker_owned = session.worker_connection_requirement()->load();
    if (!worker_owned && video::last_encoder_probe_supported_ref_frames_invalidation) {
      ss << "a=x-nv-video[0].refPicInvalidation:1"sv << std::endl;
    }

    if (!worker_owned && video::active_hevc_mode != 1) {
      ss << "sprop-parameter-sets=AAAAAU"sv << std::endl;
    }

    if (!worker_owned && video::active_av1_mode != 1) {
      ss << "a=rtpmap:98 AV1/90000"sv << std::endl;
    }

#ifdef POLARIS_BUILD_PYROWAVE
    // The line a client sniffs for to learn this host can do it, in the same shape as AV1's. A
    // Moonlight client reads an rtpmap it has no name for and ignores it, so advertising costs
    // nothing, and a client that does know the name still has to ask before it gets it.
    //
    // Only when a device here can actually run the compute shaders: there is no software fallback
    // for this codec, so a host that offers it and then cannot is a stream that fails rather than
    // one that degrades.
    if (!worker_owned && pyrowave_encode::available()) {
      ss << "a=rtpmap:99 PYROWAVE/90000"sv << std::endl;
      // The codec revision and the colourimetry, which a decoder cannot infer and must match. A
      // client that does not know one of these strings is expected not to ask for the codec at all.
      //
      // A list, space separated, because there is one token per colourimetry and a host that can do
      // both offers both. A client looks for its own token as a whole element: a substring search
      // would let a "-v1" client accept a "-v10" host, and matching the whole value would make
      // offering a second token break every client that only knows the first.
      ss << "a=fmtp:99 "sv << pyrowave_encode::profile_token;
      if (session.pyrowave_sdr_source == pyrowave_availability::sdr_source_e::none &&
          pyrowave_encode::hdr_available()) {
        ss << ' ' << pyrowave_encode::hdr_profile_token;
      }
      ss << std::endl;
    }
#endif

    if (!session.surround_params.empty()) {
      // If we have our own surround parameters, advertise them twice first
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
      ss << "a=fmtp:97 surround-params="sv << session.surround_params << std::endl;
    }

    for (int x = 0; x < (worker_owned ? 2 : audio::MAX_STREAM_CONFIG); ++x) {
      auto &stream_config = audio::stream_configs[x];
      std::uint8_t mapping[platf::speaker::MAX_SPEAKERS];

      auto mapping_p = stream_config.mapping;

      /**
       * GFE advertises incorrect mapping for normal quality configurations,
       * as a result, Moonlight rotates all channels from index '3' to the right
       * To work around this, rotate channels to the left from index '3'
       */
      if (x == audio::SURROUND51 || x == audio::SURROUND71) {
        std::copy_n(mapping_p, stream_config.channelCount, mapping);
        std::rotate(mapping + 3, mapping + 4, mapping + audio::MAX_STREAM_CONFIG);

        mapping_p = mapping;
      }

      ss << "a=fmtp:97 surround-params="sv << stream_config.channelCount << stream_config.streams << stream_config.coupledStreams;

      std::for_each_n(mapping_p, stream_config.channelCount, [&ss](std::uint8_t digit) {
        ss << (char) (digit + '0');
      });

      ss << std::endl;
    }

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, ss.str());
  }

  void cmd_setup(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM options[4] {};

    auto &seqn = options[0];
    auto &session_option = options[1];
    auto &port_option = options[2];
    auto &payload_option = options[3];

    seqn.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    seqn.content = const_cast<char *>(seqn_str.c_str());

    std::string_view type = setup_stream_type({req->message.request.target});

    std::uint16_t port;
    if (type == "audio"sv) {
      port = net::map_port(stream::AUDIO_STREAM_PORT);
    } else if (type == "video"sv) {
      port = net::map_port(stream::VIDEO_STREAM_PORT);
    } else if (type == "control"sv) {
      port = net::map_port(stream::CONTROL_PORT);
    } else {
      cmd_not_found(sock, session, std::move(req));

      return;
    }

    seqn.next = &session_option;

    session_option.option = const_cast<char *>("Session");
    session_option.content = const_cast<char *>("DEADBEEFCAFE;timeout = 90");

    session_option.next = &port_option;

    // Moonlight merely requires 'server_port=<port>'
    auto port_value = std::format("server_port={}", static_cast<int>(port));

    port_option.option = const_cast<char *>("Transport");
    port_option.content = port_value.data();

    // Send identifiers that will be echoed in the other connections
    auto connect_data = std::to_string(session.control_connect_data);
    if (type == "control"sv) {
      payload_option.option = const_cast<char *>("X-SS-Connect-Data");
      payload_option.content = connect_data.data();
    } else {
      payload_option.option = const_cast<char *>("X-SS-Ping-Payload");
      payload_option.content = session.av_ping_payload.data();
    }

    port_option.next = &payload_option;

    respond(sock, session, &seqn, 200, "OK", req->sequenceNumber, {});
  }

  void cmd_announce(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // Any rejected ANNOUNCE is terminal for this exact launch. Keep selected
    // multiseat authority from lingering until the pending-launch timer, while
    // preserving the ordinary unselected path through the same no-op seam.
    auto finish_rejected_launch = util::fail_guard([&session]() {
      launch_session_finish(
        session.id,
        session.lifecycle_generation.value_or(0)
      );
    });

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    std::string_view payload {req->payload, (size_t) req->payloadLength};

    std::vector<std::string_view> lines;

    auto whitespace = [](char ch) {
      return ch == '\n' || ch == '\r';
    };

    {
      auto pos = std::begin(payload);
      auto begin = pos;
      while (pos != std::end(payload)) {
        if (whitespace(*pos++)) {
          lines.emplace_back(begin, pos - begin - 1);

          while (pos != std::end(payload) && whitespace(*pos)) {
            ++pos;
          }
          begin = pos;
        }
      }
    }

    std::string_view client;
    std::unordered_map<std::string_view, std::string_view> args;
    std::size_t reception_echoes = 0;
    std::string_view reception_echo;

    for (auto line : lines) {
      auto type = line.substr(0, 2);
      if (type == "s="sv) {
        client = line.substr(2);
      } else if (type == "a=") {
        auto pos = line.find(':');

        auto name = line.substr(2, pos - 2);
        auto val = announce_attribute_value(line.substr(pos + 1));
        if (name == stream_native_reception::echo_attribute) {
          ++reception_echoes;
          reception_echo = line.substr(pos + 1);  // Exact optional version, without numeric coercion.
        }
        args.emplace(name, val);
      }
    }

    // Initialize any omitted parameters to defaults
    args.try_emplace("x-nv-video[0].encoderCscMode"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].bitStreamFormat"sv, "0"sv);
    args.try_emplace("x-nv-video[0].dynamicRangeMode"sv, "0"sv);
    args.try_emplace("x-nv-aqos.packetDuration"sv, "5"sv);
    args.try_emplace("x-nv-general.useReliableUdp"sv, "1"sv);
    args.try_emplace("x-nv-vqos[0].fec.minRequiredFecPackets"sv, "0"sv);
    args.try_emplace("x-nv-general.featureFlags"sv, "135"sv);
    args.try_emplace("x-ml-general.featureFlags"sv, "0"sv);
    args.try_emplace("x-nv-vqos[0].qosTrafficType"sv, "5"sv);
    args.try_emplace("x-nv-aqos.qosTrafficType"sv, "4"sv);
    args.try_emplace("x-ml-video.configuredBitrateKbps"sv, "0"sv);
    args.try_emplace("x-ss-general.encryptionEnabled"sv, "0"sv);
    args.try_emplace("x-ss-video[0].chromaSamplingType"sv, "0"sv);
    args.try_emplace("x-ss-video[0].intraRefresh"sv, "0"sv);
    args.try_emplace("x-nv-video[0].clientRefreshRateX100"sv, "0"sv);

    stream::config_t config;

    std::int64_t configuredBitrateKbps;
    config.audio.flags[audio::config_t::HOST_AUDIO] = session.host_audio;
    try {
      config.audio.channels = util::from_view(args.at("x-nv-audio.surround.numChannels"sv));
      config.audio.mask = util::from_view(args.at("x-nv-audio.surround.channelMask"sv));
      config.audio.packetDuration = util::from_view(args.at("x-nv-aqos.packetDuration"sv));

      config.audio.flags[audio::config_t::HIGH_QUALITY] =
        util::from_view(args.at("x-nv-audio.surround.AudioQuality"sv));

      config.controlProtocolType = util::from_view(args.at("x-nv-general.useReliableUdp"sv));
      config.packetsize = util::from_view(args.at("x-nv-video[0].packetSize"sv));
      config.minRequiredFecPackets = util::from_view(args.at("x-nv-vqos[0].fec.minRequiredFecPackets"sv));
      config.mlFeatureFlags = util::from_view(args.at("x-ml-general.featureFlags"sv));
      config.audioQosType = util::from_view(args.at("x-nv-aqos.qosTrafficType"sv));
      config.videoQosType = util::from_view(args.at("x-nv-vqos[0].qosTrafficType"sv));
      config.encryptionFlagsEnabled = util::from_view(args.at("x-ss-general.encryptionEnabled"sv));
      config.native_reception_enabled = stream_native_reception::negotiated(
        true, session.packet_reception_feedback_offered.load(), reception_echo, reception_echoes,
        config.mlFeatureFlags, config.controlProtocolType, config.encryptionFlagsEnabled);

      // Legacy clients use nvFeatureFlags to indicate support for audio encryption
      if (util::from_view(args.at("x-nv-general.featureFlags"sv)) & 0x20) {
        config.encryptionFlagsEnabled |= SS_ENC_AUDIO;
      }

      config.monitor.height = util::from_view(args.at("x-nv-video[0].clientViewportHt"sv));
      config.monitor.width = util::from_view(args.at("x-nv-video[0].clientViewportWd"sv));
      if (!video::configure_announced_rates(config.monitor,
            util::from_view(args.at("x-nv-video[0].maxFPS"sv)),
            util::from_view(args.at("x-nv-video[0].clientRefreshRateX100"sv)),
            session.fps, config::video.limit_framerate)) {
        respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
        return;
      }
      config.monitor.bitrate = util::from_view(args.at("x-nv-vqos[0].bw.maximumBitrateKbps"sv));
      config.monitor.slicesPerFrame = util::from_view(args.at("x-nv-video[0].videoEncoderSlicesPerFrame"sv));
      config.monitor.numRefFrames = util::from_view(args.at("x-nv-video[0].maxNumReferenceFrames"sv));
      config.monitor.encoderCscMode = util::from_view(args.at("x-nv-video[0].encoderCscMode"sv));
      config.monitor.videoFormat = util::from_view(args.at("x-nv-vqos[0].bitStreamFormat"sv));
      config.monitor.dynamicRange = util::from_view(args.at("x-nv-video[0].dynamicRangeMode"sv));
      config.monitor.chromaSamplingType = util::from_view(args.at("x-ss-video[0].chromaSamplingType"sv));
      config.monitor.enableIntraRefresh = util::from_view(args.at("x-ss-video[0].intraRefresh"sv));

      // A watcher decodes the owner's stream as it is, so its codec stays pinned for the check below.
      if (session.preferred_codec && !session.watch_only) {
        const auto client_requested_codec = codec_name_for_video_format(config.monitor.videoFormat);
        if (client_requested_codec != *session.preferred_codec) {
          BOOST_LOG(info) << "Session codec preference ["sv << *session.preferred_codec
                          << "] differs from client requested codec ["sv << client_requested_codec
                          << "]; honoring client request for this RTSP session"sv;
          session.preferred_codec.reset();
        }
      }

      config.monitor.input_only = session.input_only;

      configuredBitrateKbps = util::from_view(args.at("x-ml-video.configuredBitrateKbps"sv));

      if (!configuredBitrateKbps) {
        configuredBitrateKbps = config.monitor.bitrate;
      }

      BOOST_LOG(info) << "Client Requested bitrate is [" << configuredBitrateKbps << "kbps]";

      // A resolved launch target belongs to this RTSP session. Never publish it
      // through config::video.max_bitrate: that is the stable configured host
      // capability used by other clients' deterministic /optimize requests.
      const bool pyrowave_request = config.monitor.videoFormat == video::VIDEO_FORMAT_PYROWAVE;
      const auto ceiling = session_bitrate_ceiling(
        configuredBitrateKbps,
        pyrowave_request,
        session.target_bitrate_kbps,
        session.target_bitrate_source,
        config::video.max_bitrate
      );
      // Hack: Restore bitrate for warp mode
      size_t warp_factor = std::round((float)config.monitor.framerate * 1000 / session.fps);
      if (config::video.limit_framerate && warp_factor >= 2) {
        BOOST_LOG(info) << "Warp factor [" << warp_factor << "] engaged";
      }
      const auto effective_warp_factor = config::video.limit_framerate ? warp_factor : 1;
      // The client's own request, the warp and the cap are recorded on the stream, so session status can
      // say what the host did to the request on the way to the total it splits.
      configuredBitrateKbps = bound_session_request(
        config.bitrate_request,
        configuredBitrateKbps,
        effective_warp_factor,
        ceiling
      );
      if (config.bitrate_request.cap_kbps > 0 && pyrowave_request) {
        BOOST_LOG(info) << "PyroWave: "sv << ceiling.source << " caps the client's request of "sv
                        << config.bitrate_request.client_kbps << " kbps at "sv << ceiling.ceiling_kbps << " kbps"sv;
      }
      if (config.bitrate_request.set_aside_kbps > 0) {
        BOOST_LOG(info) << "PyroWave: keeping the client's request of "sv << config.bitrate_request.client_kbps
                        << " kbps; the launch resolved "sv << ceiling.set_aside_kbps << " kbps from "sv
                        << ceiling.set_aside_source << ", sized before the codec was known, and PyroWave does not apply it"sv;
      }

      BOOST_LOG(info) << "Host Streaming bitrate is [" << configuredBitrateKbps << "kbps]";

    } catch (std::out_of_range &) {
      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    if (session.worker_connection_requirement()->load()) {
      if (const auto mismatch = worker_media_mismatch(session, config)) {
        BOOST_LOG(warning) << *mismatch;
        respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
        return;
      }
    }

    // When using stereo audio, the audio quality is (strangely) indicated by whether the Host field
    // in the RTSP message matches a local interface's IP address. Fortunately, Moonlight always sends
    // 0.0.0.0 when it wants low quality, so it is easy to check without enumerating interfaces.
    if (config.audio.channels == 2) {
      for (auto option = req->options; option != nullptr; option = option->next) {
        if ("Host"sv == option->option) {
          std::string_view content {option->content};
          BOOST_LOG(debug) << "Found Host: "sv << content;
          config.audio.flags[audio::config_t::HIGH_QUALITY] = (content.find("0.0.0.0"sv) == std::string::npos);
        }
      }
    } else if (session.surround_params.length() > 3) {
      // Channels
      std::uint8_t c = session.surround_params[0] - '0';
      // Streams
      std::uint8_t n = session.surround_params[1] - '0';
      // Coupled streams
      std::uint8_t m = session.surround_params[2] - '0';
      auto valid = false;
      if ((c == 6 || c == 8) && c == config.audio.channels && n + m == c && session.surround_params.length() == c + 3) {
        config.audio.customStreamParams.channelCount = c;
        config.audio.customStreamParams.streams = n;
        config.audio.customStreamParams.coupledStreams = m;
        valid = true;
        for (std::uint8_t i = 0; i < c; i++) {
          config.audio.customStreamParams.mapping[i] = session.surround_params[i + 3] - '0';
          if (config.audio.customStreamParams.mapping[i] >= c) {
            valid = false;
            break;
          }
        }
      }
      config.audio.flags[audio::config_t::CUSTOM_SURROUND_PARAMS] = valid;
    }

    config.audio.input_only = session.input_only;

    // If the client sent a configured bitrate, we will choose the actual bitrate ourselves
    // by using FEC percentage and audio quality settings. If the calculated bitrate ends up
    // too low, we'll allow it to exceed the limits rather than reducing the encoding bitrate
    // down to nearly nothing.
    //
    // FEC comes off so video traffic with its FEC shards stays inside the selected bitrate,
    // then the audio (at most a fifth), then 500 kbps of A/V packet overhead and control
    // traffic (at most a tenth). stream_bitrate holds the arithmetic, so PyroWave's advice can
    // say what to request for a given encoder rate using exactly these steps. The split is
    // recorded on the stream, audio and FEC whether or not there was a request to split, and
    // session status reports it as bitrate_units.
    if (const auto encoderKbps = stream_bitrate::split_request(
          config.bitrate_request,
          configuredBitrateKbps,
          config::stream.fec_percentage,
          stream_bitrate::audio_kbps(config.audio.flags[audio::config_t::HIGH_QUALITY], config.audio.channels)
        )) {
      BOOST_LOG(debug) << "Client configured bitrate is "sv << configuredBitrateKbps << " Kbps"sv;
      BOOST_LOG(debug) << "Final adjusted video encoding bitrate is "sv << *encoderKbps << " Kbps"sv;
      config.monitor.bitrate = static_cast<int>(*encoderKbps);
    }

    // IMPORTANT: do NOT call video::active_encoder_runtime_supports_config() here.
    // That path opens a full capture display + validate_config on the RTSP thread
    // (reset_display → portal ScreenCast). Under gamescope_stream that blocks
    // ANNOUNCE for tens of seconds, Moonlight times out with "no handshake",
    // and UDP video/control never bind. Codec mode gates below are enough for
    // reject; live capture will fail closed later if the runtime cannot encode.
    if (config.monitor.videoFormat != 0) {
      BOOST_LOG(debug)
        << "RTSP ANNOUNCE: accepting client codec format="sv << config.monitor.videoFormat
        << " without runtime display reprob (encoder="sv << video::active_encoder_name()
        << ")"sv;
    }

    if (config.monitor.videoFormat == 1 && video::active_hevc_mode == 1) {
      BOOST_LOG(warning) << "HEVC is disabled, yet the client requested HEVC"sv;

      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    if (config.monitor.videoFormat == video::VIDEO_FORMAT_PYROWAVE) {
      bool can_pyrowave = false;
      bool can_pyrowave_hdr = false;
#ifdef POLARIS_BUILD_PYROWAVE
      can_pyrowave = pyrowave_encode::available();
      can_pyrowave_hdr = pyrowave_encode::hdr_available();
#endif
      // Every judgement this request needs that does not touch a display, in one pure function so it
      // can be tested without a client. See the note above about not probing the runtime from here.
      if (const auto refusal = video::pyrowave_announce_refusal(config.monitor, can_pyrowave,
                                                               can_pyrowave_hdr, session.pyrowave_sdr_source)) {
        BOOST_LOG(warning) << *refusal;

        respond(sock, session, &option, 400, refusal->c_str(), req->sequenceNumber, {});
        return;
      }
    }

    if (config.monitor.videoFormat == 2 && video::active_av1_mode == 1) {
      // The client has no reason to show for this refusal, so the log says what took AV1 away.
      BOOST_LOG(warning) << video::av1_announce_refusal(::config::video.av1_mode, video::active_encoder_selection_info());

      respond(sock, session, &option, 400, "BAD REQUEST", req->sequenceNumber, {});
      return;
    }

    // Where the handshake leaves the encoder: where the split left it, or for a watcher its owner's rate,
    // which is no split of its own request. Recorded on the stream for session status, and the last
    // write of the encoder rate here.
    config.monitor.bitrate = stream_bitrate::settle_encoder(
      config.bitrate_request,
      config.monitor.bitrate,
      session.watch_only ? session.target_bitrate_kbps : std::nullopt
    );
    if (const auto mismatch = watch_profile_mismatch(session, config)) {
      BOOST_LOG(warning) << *mismatch;
      respond(sock, session, &option, 412, "Precondition Failed", req->sequenceNumber, {});
      return;
    }

    // Refusals that depend on what capture can do for this codec, made before the client builds a
    // decoder for a stream that would carry nothing. A launch that named its codec was refused on the
    // same grounds with its reason; one that did not learns only this status, so it is one no other
    // ANNOUNCE refusal uses. A worker stream and an input only one capture nothing here.
    if (!session.worker_connection_requirement()->load() && !session.input_only) {
      const bool wants_pyrowave = config.monitor.videoFormat == video::VIDEO_FORMAT_PYROWAVE;
      auto refusal = capture_in_use_refusal(wants_pyrowave);
      if (!refusal && wants_pyrowave) {
        refusal = video::pyrowave_session_capture_refusal();
      }
      if (refusal) {
        BOOST_LOG(warning) << "Refusing RTSP setup ["sv << refusal->code << "]: "sv
                           << launch_failure::status_message(*refusal);
        respond(sock, session, &option, 503, "Service Unavailable", req->sequenceNumber, {});
        return;
      }
    }

    // Check that any required encryption is enabled
    auto encryption_mode = net::encryption_mode_for_address(sock.remote_endpoint().address());
    if (encryption_mode == config::ENCRYPTION_MODE_MANDATORY &&
        (config.encryptionFlagsEnabled & (SS_ENC_VIDEO | SS_ENC_AUDIO)) != (SS_ENC_VIDEO | SS_ENC_AUDIO)) {
      BOOST_LOG(error) << "Rejecting client that cannot comply with mandatory encryption requirement"sv;

      respond(sock, session, &option, 403, "Forbidden", req->sequenceNumber, {});
      return;
    }

    if (session.is_cancelled()) {
      BOOST_LOG(info) << "Rejecting RTSP setup for a cancelled launch session"sv;
      launch_session_finish(
        session.id,
        session.lifecycle_generation.value_or(0)
      );
      finish_rejected_launch.disable();
      respond(sock, session, &option, 409, "Conflict", req->sequenceNumber, {});
      return;
    }

    auto stream_session = stream::session::alloc(config, session);
    const auto remote_address = sock.remote_endpoint().address().to_string();
    const auto start_result = server->insert_and_start_if_not_cancelled(stream_session, session, remote_address);
    if (start_result == rtsp_server_t::insert_start_result_e::cancelled) {
      BOOST_LOG(info) << "Rejecting RTSP setup cancelled during session handoff"sv;
      launch_session_finish(
        session.id,
        session.lifecycle_generation.value_or(0)
      );
      finish_rejected_launch.disable();
      respond(sock, session, &option, 409, "Conflict", req->sequenceNumber, {});
      return;
    }
    if (start_result == rtsp_server_t::insert_start_result_e::failed) {
      BOOST_LOG(error) << "Failed to start a streaming session"sv;
      const auto failed_session_token = session.session_token;
      launch_session_finish(
        session.id,
        session.lifecycle_generation.value_or(0)
      );
      finish_rejected_launch.disable();
      request_abandoned_desktop_takeover_teardown(failed_session_token);
      respond(sock, session, &option, 500, "Internal Server Error", req->sequenceNumber, {});
      return;
    }

    finish_rejected_launch.disable();
    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

  void cmd_play(rtsp_server_t *server, tcp::socket &sock, launch_session_t &session, msg_t &&req) {
    OPTION_ITEM option {};

    // I know these string literals will not be modified
    option.option = const_cast<char *>("CSeq");

    auto seqn_str = std::to_string(req->sequenceNumber);
    option.content = const_cast<char *>(seqn_str.c_str());

    respond(sock, session, &option, 200, "OK", req->sequenceNumber, {});
  }

  void start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    server.map("OPTIONS"sv, &cmd_option);
    server.map("DESCRIBE"sv, &cmd_describe);
    server.map("SETUP"sv, &cmd_setup);
    server.map("ANNOUNCE"sv, &cmd_announce);
    server.map("PLAY"sv, &cmd_play);

    boost::system::error_code ec;
    if (server.bind(net::af_from_enum_string(config::sunshine.address_family), net::map_port(rtsp_stream::RTSP_SETUP_PORT), ec)) {
      // Every Sunshine-family host listens here, so the usual reason is another
      // one running: a second Polaris launched from the desktop next to the
      // service, or a fork on the same machine. Name the holder while the
      // process that can see it still exists, and keep the reason in the crash
      // record, where the bundle shows "unspecified" otherwise.
      const auto port = net::map_port(rtsp_stream::RTSP_SETUP_PORT);
      const auto holder = net::describe_port_holder(port);
      BOOST_LOG(fatal) << "Couldn't bind RTSP server to port ["sv << port << "], " << ec.message()
                       << (holder.empty() ? std::string {} : "; " + holder)
                       << ". Only one streaming host can own this port; stop the other one "
                          "(systemctl --user stop polaris, or the other program) and start Polaris again."sv;
      static std::string rtsp_port_reason;
      rtsp_port_reason = "RTSP port " + std::to_string(port) + " in use" + (holder.empty() ? std::string {} : ", " + holder);
      lifetime::note_shutdown_reason(rtsp_port_reason.c_str());
      shutdown_event->raise(true);

      return;
    }

    std::thread rtsp_thread {[&shutdown_event] {
      auto broadcast_shutdown_event = mail::man->event<bool>(mail::broadcast_shutdown);

      while (!shutdown_event->peek()) {
        server.iterate();

        if (broadcast_shutdown_event->peek()) {
          server.clear();
        } else {
          // cleanup all stopped sessions
          server.clear(false);
        }
      }

      server.clear();
    }};

    // Wait for shutdown
    shutdown_event->view();

    // Stop the server and join the server thread
    server.stop();
    rtsp_thread.join();
  }

  void print_msg(PRTSP_MESSAGE msg) {
    std::string_view type = msg->type == TYPE_RESPONSE ? "RESPONSE"sv : "REQUEST"sv;

    std::string_view payload {msg->payload, (size_t) msg->payloadLength};
    std::string_view protocol {msg->protocol};
    auto seqnm = msg->sequenceNumber;
    std::string_view messageBuffer {msg->messageBuffer};

    BOOST_LOG(debug) << "type ["sv << type << ']';
    BOOST_LOG(debug) << "sequence number ["sv << seqnm << ']';
    BOOST_LOG(debug) << "protocol :: "sv << protocol;
    BOOST_LOG(debug) << "payload :: "sv << payload;

    if (msg->type == TYPE_RESPONSE) {
      auto &resp = msg->message.response;

      auto statuscode = resp.statusCode;
      std::string_view status {resp.statusString};

      BOOST_LOG(debug) << "statuscode :: "sv << statuscode;
      BOOST_LOG(debug) << "status :: "sv << status;
    } else {
      auto &req = msg->message.request;

      std::string_view command {req.command};
      std::string_view target {req.target};

      BOOST_LOG(debug) << "command :: "sv << command;
      BOOST_LOG(debug) << "target :: "sv << target;
    }

    for (auto option = msg->options; option != nullptr; option = option->next) {
      std::string_view content {option->content};
      std::string_view name {option->option};

      BOOST_LOG(debug) << name << " :: "sv << content;
    }

    BOOST_LOG(debug) << "---Begin MessageBuffer---"sv << std::endl
                     << messageBuffer << std::endl
                     << "---End MessageBuffer---"sv << std::endl;
  }
}  // namespace rtsp_stream
