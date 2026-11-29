/**
 * @file src/platform/common.h
 * @brief Declarations for common platform specific utilities.
 */
#pragma once

// standard includes
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

// lib includes
#include <boost/core/noncopyable.hpp>
#ifndef _WIN32
  #include <boost/asio/ip/address.hpp>
  #include <boost/process/v1/child.hpp>
  #include <boost/process/v1/group.hpp>
  #include <boost/process/v1/environment.hpp>
#endif

// local includes
#include "src/config.h"
#include "src/capture_generation.h"
#include "src/logging.h"
#include "src/thread_safe.h"
#include "src/utility.h"
#include "src/video_colorspace.h"
#include "src/vrr_session_policy.h"
#include "src/vrr_source_time_receipt.h"
#include "src/game_mode_adaptive_sync.h"

extern "C" {
#include <moonlight-common-c/src/Limelight.h>

// The Steam Controller (2026) came to moonlight-common-c after the copy Polaris pins
// (upstream master, August 2026). These are the protocol's values, so a client that
// sends them is understood before the pinned copy moves.
#ifndef LI_CTYPE_STEAM
  #define LI_CTYPE_STEAM 0x04
#endif
#ifndef LI_CCAP_DUAL_TOUCHPAD
  #define LI_CCAP_DUAL_TOUCHPAD 0x100
#endif
}

using namespace std::literals;

struct sockaddr;
struct AVFrame;
struct AVBufferRef;
struct AVHWFramesContext;
struct AVCodecContext;
struct AVDictionary;

#ifdef _WIN32
// Forward declarations of boost classes to avoid having to include boost headers
// here, which results in issues with Windows.h and WinSock2.h include order.
namespace boost {
  namespace asio {
    namespace ip {
      class address;
    }  // namespace ip
  }  // namespace asio

  namespace filesystem {
    class path;
  }

  namespace process::inline v1 {
    class child;
    class group;
    template<typename Char>
    class basic_environment;
    typedef basic_environment<char> environment;
  }  // namespace process::inline v1
}  // namespace boost
#endif
namespace video {
  struct config_t;
}  // namespace video

namespace nvenc {
  class nvenc_base;
}

namespace vrr_clock {
  struct proof_t;
  class compositor_lease_t;
}  // namespace vrr_clock

namespace platf {
  // Limited by bits in activeGamepadMask
  constexpr auto MAX_GAMEPADS = 16;

  constexpr std::uint32_t DPAD_UP = 0x0001;
  constexpr std::uint32_t DPAD_DOWN = 0x0002;
  constexpr std::uint32_t DPAD_LEFT = 0x0004;
  constexpr std::uint32_t DPAD_RIGHT = 0x0008;
  constexpr std::uint32_t START = 0x0010;
  constexpr std::uint32_t BACK = 0x0020;
  constexpr std::uint32_t LEFT_STICK = 0x0040;
  constexpr std::uint32_t RIGHT_STICK = 0x0080;
  constexpr std::uint32_t LEFT_BUTTON = 0x0100;
  constexpr std::uint32_t RIGHT_BUTTON = 0x0200;
  constexpr std::uint32_t HOME = 0x0400;
  constexpr std::uint32_t A = 0x1000;
  constexpr std::uint32_t B = 0x2000;
  constexpr std::uint32_t X = 0x4000;
  constexpr std::uint32_t Y = 0x8000;
  constexpr std::uint32_t PADDLE1 = 0x010000;
  constexpr std::uint32_t PADDLE2 = 0x020000;
  constexpr std::uint32_t PADDLE3 = 0x040000;
  constexpr std::uint32_t PADDLE4 = 0x080000;
  constexpr std::uint32_t TOUCHPAD_BUTTON = 0x100000;
  constexpr std::uint32_t MISC_BUTTON = 0x200000;

  struct supported_gamepad_t {
    std::string name;
    bool is_enabled;
    std::string reason_disabled;
  };

  enum class gamepad_feedback_e {
    rumble,  ///< Rumble
    rumble_triggers,  ///< Rumble triggers
    set_motion_event_state,  ///< Set motion event state
    set_rgb_led,  ///< Set RGB LED
    set_adaptive_triggers,  ///< Set adaptive triggers
  };

  struct gamepad_feedback_msg_t {
    static gamepad_feedback_msg_t make_rumble(std::uint16_t id, std::uint16_t lowfreq, std::uint16_t highfreq) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::rumble;
      msg.id = id;
      msg.data.rumble = {lowfreq, highfreq};
      return msg;
    }

    static gamepad_feedback_msg_t make_rumble_triggers(std::uint16_t id, std::uint16_t left, std::uint16_t right) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::rumble_triggers;
      msg.id = id;
      msg.data.rumble_triggers = {left, right};
      return msg;
    }

    static gamepad_feedback_msg_t make_motion_event_state(std::uint16_t id, std::uint8_t motion_type, std::uint16_t report_rate) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_motion_event_state;
      msg.id = id;
      msg.data.motion_event_state.motion_type = motion_type;
      msg.data.motion_event_state.report_rate = report_rate;
      return msg;
    }

    static gamepad_feedback_msg_t make_rgb_led(std::uint16_t id, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_rgb_led;
      msg.id = id;
      msg.data.rgb_led = {r, g, b};
      return msg;
    }

    static gamepad_feedback_msg_t make_adaptive_triggers(std::uint16_t id, uint8_t event_flags, uint8_t type_left, uint8_t type_right, const std::array<uint8_t, 10> &left, const std::array<uint8_t, 10> &right) {
      gamepad_feedback_msg_t msg;
      msg.type = gamepad_feedback_e::set_adaptive_triggers;
      msg.id = id;
      msg.data.adaptive_triggers = {.event_flags = event_flags, .type_left = type_left, .type_right = type_right, .left = left, .right = right};
      return msg;
    }

    gamepad_feedback_e type;
    std::uint16_t id;

    union {
      struct {
        std::uint16_t lowfreq;
        std::uint16_t highfreq;
      } rumble;

      struct {
        std::uint16_t left_trigger;
        std::uint16_t right_trigger;
      } rumble_triggers;

      struct {
        std::uint16_t report_rate;
        std::uint8_t motion_type;
      } motion_event_state;

      struct {
        std::uint8_t r;
        std::uint8_t g;
        std::uint8_t b;
      } rgb_led;

      struct {
        uint16_t controllerNumber;
        uint8_t event_flags;
        uint8_t type_left;
        uint8_t type_right;
        std::array<uint8_t, 10> left;
        std::array<uint8_t, 10> right;
      } adaptive_triggers;
    } data;
  };

  using feedback_queue_t = safe::mail_raw_t::queue_t<gamepad_feedback_msg_t>;

  namespace speaker {
    enum speaker_e {
      FRONT_LEFT,  ///< Front left
      FRONT_RIGHT,  ///< Front right
      FRONT_CENTER,  ///< Front center
      LOW_FREQUENCY,  ///< Low frequency
      BACK_LEFT,  ///< Back left
      BACK_RIGHT,  ///< Back right
      SIDE_LEFT,  ///< Side left
      SIDE_RIGHT,  ///< Side right
      MAX_SPEAKERS,  ///< Maximum number of speakers
    };

    constexpr std::uint8_t map_stereo[] {
      FRONT_LEFT,
      FRONT_RIGHT
    };
    constexpr std::uint8_t map_surround51[] {
      FRONT_LEFT,
      FRONT_RIGHT,
      FRONT_CENTER,
      LOW_FREQUENCY,
      BACK_LEFT,
      BACK_RIGHT,
    };
    constexpr std::uint8_t map_surround71[] {
      FRONT_LEFT,
      FRONT_RIGHT,
      FRONT_CENTER,
      LOW_FREQUENCY,
      BACK_LEFT,
      BACK_RIGHT,
      SIDE_LEFT,
      SIDE_RIGHT,
    };
  }  // namespace speaker

  enum class mem_type_e {
    system,  ///< System memory
    vaapi,  ///< VAAPI
    dxgi,  ///< DXGI
    cuda,  ///< CUDA
    vulkan,  ///< Vulkan
    /**
     * @brief Vulkan, on the device the compute codec owns rather than the one FFmpeg built.
     *
     * Its own value rather than sharing vulkan, because this is what the capture backends read to
     * decide what to offer a session, and the two devices want different things: this one imports a
     * dmabuf directly and has no FFmpeg frames context behind it. Sharing the value would have meant
     * changing what every FFmpeg Vulkan session is offered in order to change this one.
     */
    vulkan_pyrowave,
    videotoolbox,  ///< VideoToolbox
    unknown  ///< Unknown
  };

  enum class pix_fmt_e {
    yuv420p,  ///< YUV 4:2:0
    yuv420p10,  ///< YUV 4:2:0 10-bit
    nv12,  ///< NV12
    p010,  ///< P010
    ayuv,  ///< AYUV
    yuv444p16,  ///< Planar 10-bit (shifted to 16-bit) YUV 4:4:4
    y410,  ///< Y410
    unknown  ///< Unknown
  };

  inline std::string_view from_pix_fmt(pix_fmt_e pix_fmt) {
    using namespace std::literals;
#define _CONVERT(x) \
  case pix_fmt_e::x: \
    return #x##sv
    switch (pix_fmt) {
      _CONVERT(yuv420p);
      _CONVERT(yuv420p10);
      _CONVERT(nv12);
      _CONVERT(p010);
      _CONVERT(ayuv);
      _CONVERT(yuv444p16);
      _CONVERT(y410);
      _CONVERT(unknown);
    }
#undef _CONVERT

    return "unknown"sv;
  }

  enum class frame_transport_e {
    shm,
    dmabuf,
    dxgi_duplication,
    wgc,
    d3d11_shared,
    internal,
    unknown,
  };

  inline std::string_view from_frame_transport(frame_transport_e transport) {
#define _CONVERT(x) \
  case frame_transport_e::x: \
    return #x##sv
    switch (transport) {
      _CONVERT(shm);
      _CONVERT(dmabuf);
      _CONVERT(dxgi_duplication);
      _CONVERT(wgc);
      _CONVERT(d3d11_shared);
      _CONVERT(internal);
      _CONVERT(unknown);
    }
#undef _CONVERT

    return "unknown"sv;
  }

  enum class frame_residency_e {
    cpu,
    gpu,
    unknown,
  };

  inline std::string_view from_frame_residency(frame_residency_e residency) {
#define _CONVERT(x) \
  case frame_residency_e::x: \
    return #x##sv
    switch (residency) {
      _CONVERT(cpu);
      _CONVERT(gpu);
      _CONVERT(unknown);
    }
#undef _CONVERT

    return "unknown"sv;
  }

  enum class frame_format_e {
    bgra8,
    rgba16f,
    nv12,
    p010,
    yuv420p,
    yuv420p10,
    ayuv,
    yuv444p16,
    y410,
    unknown,
  };

  inline std::string_view from_frame_format(frame_format_e format) {
#define _CONVERT(x) \
  case frame_format_e::x: \
    return #x##sv
    switch (format) {
      _CONVERT(bgra8);
      _CONVERT(rgba16f);
      _CONVERT(nv12);
      _CONVERT(p010);
      _CONVERT(yuv420p);
      _CONVERT(yuv420p10);
      _CONVERT(ayuv);
      _CONVERT(yuv444p16);
      _CONVERT(y410);
      _CONVERT(unknown);
    }
#undef _CONVERT

    return "unknown"sv;
  }

  // Actual four-byte CPU pixel packing, separate from the telemetry format class.
  // Unspecified preserves existing BGRA8 producers, including the black primer.
  enum class ram_pixel_layout_e {
    unspecified,
    bgra8,
    xbgr2101010_le,
    xrgb2101010_le,
  };

  struct frame_metadata_t {
    frame_transport_e transport {frame_transport_e::unknown};
    frame_residency_e residency {frame_residency_e::unknown};
    frame_format_e format {frame_format_e::unknown};
    std::string device;
    ram_pixel_layout_e ram_pixel_layout {ram_pixel_layout_e::unspecified};
  };

  struct runtime_state_t {
    bool requested_headless = false;
    bool effective_headless = false;
    bool gpu_native_override_active = false;
    std::string backend_name;  ///< labwc | gamescope | portal | host | virtual_display | …
    std::string path_id;  ///< stream path selection id (headless_stream, desktop_display, …)
    double reported_output_refresh_hz = 0.0;  ///< Current mode reported by the private runtime.
  };

  // Dimensions for touchscreen input
  struct touch_port_t {
    int offset_x, offset_y;
    int width, height;
  };

  // These values must match Limelight-internal.h's SS_FF_* constants!
  namespace platform_caps {
    typedef uint32_t caps_t;

    constexpr caps_t pen_touch = 0x01;  // Pen and touch events
    constexpr caps_t controller_touch = 0x02;  // Controller touch events
  };  // namespace platform_caps

  struct gamepad_state_t {
    std::uint32_t buttonFlags;
    std::uint8_t lt;
    std::uint8_t rt;
    std::int16_t lsX;
    std::int16_t lsY;
    std::int16_t rsX;
    std::int16_t rsY;
  };

  struct gamepad_id_t {
    // The global index is used when looking up gamepads in the platform's
    // gamepad array. It identifies gamepads uniquely among all clients.
    int globalIndex;

    // The client-relative index is the controller number as reported by the
    // client. It must be used when communicating back to the client via
    // the input feedback queue.
    std::uint8_t clientRelativeIndex;
  };

  struct gamepad_arrival_t {
    std::uint8_t type;
    std::uint16_t capabilities;
    std::uint32_t supportedButtons;
  };

  struct gamepad_touch_t {
    gamepad_id_t id;
    std::uint8_t eventType;
    std::uint32_t pointerId;
    float x;
    float y;
    float pressure;
  };

  struct gamepad_motion_t {
    gamepad_id_t id;
    std::uint8_t motionType;

    // Accel: m/s^2
    // Gyro: deg/s
    float x;
    float y;
    float z;
  };

  struct gamepad_battery_t {
    gamepad_id_t id;
    std::uint8_t state;
    std::uint8_t percentage;
  };

  struct touch_input_t {
    std::uint8_t eventType;
    std::uint16_t rotation;  // Degrees (0..360) or LI_ROT_UNKNOWN
    std::uint32_t pointerId;
    float x;
    float y;
    float pressureOrDistance;  // Distance for hover and pressure for contact
    float contactAreaMajor;
    float contactAreaMinor;
  };

  struct pen_input_t {
    std::uint8_t eventType;
    std::uint8_t toolType;
    std::uint8_t penButtons;
    std::uint8_t tilt;  // Degrees (0..90) or LI_TILT_UNKNOWN
    std::uint16_t rotation;  // Degrees (0..360) or LI_ROT_UNKNOWN
    float x;
    float y;
    float pressureOrDistance;  // Distance for hover and pressure for contact
    float contactAreaMajor;
    float contactAreaMinor;
  };

  class deinit_t {
  public:
    virtual ~deinit_t() = default;
  };

  /** How a display paces its capture, as the backend that opened it knows. */
  enum class capture_pacing_e {
    unknown,
    fixed_interval,
    source_driven,
  };

  /** Where a frame's presentation time comes from, when it has one. */
  enum class presentation_clock_e {
    none,
    ext_image_copy_monotonic,  ///< ext-image-copy-capture-v1 presentation_time, "system monotonic time"
  };

  /** A display's timing route, filled by the backend at successful initialization. */
  struct capture_timing_route_t {
    capture_pacing_e pacing = capture_pacing_e::unknown;
    presentation_clock_e presentation = presentation_clock_e::none;

    bool operator==(const capture_timing_route_t &) const = default;
  };

  /** A frame's raw protocol presentation time. Never a substitute for its pacing timestamp. */
  struct source_presentation_t {
    std::optional<std::int64_t> ns;  ///< present only when representable as signed nanoseconds
    vrr_policy::presentation_status_e status = vrr_policy::presentation_status_e::missing;
    /// The backend's presentation-tracker session this sample came from; 0 when it has none.
    std::uint64_t baseline = 0;

    bool operator==(const source_presentation_t &) const = default;
  };

  /**
   * @brief Where one captured image came from, stamped once by its producer before any consumer sees it.
   *
   * Reset when a pooled image is reused, copied whole by every clone and frame view, and never
   * written while a consumer holds the image. Diagnostic evidence only: nothing here changes how a
   * frame is stamped, paced or encoded.
   */
  struct image_provenance_t {
    /// capture_generation::identity_t::generation_id; may be 0 for an ordinary desktop capture.
    std::uint64_t capture_generation_id = 0;
    /// Nonzero, producer-monotonic per successful display open or reopen; 0 is unstamped.
    std::uint64_t capture_epoch_id = 0;
    /// Unique per new source frame within the epoch, from 1; 0 is unstamped.
    std::uint64_t source_sequence = 0;
    capture_timing_route_t route;
    /// When the producer received the frame, on std::chrono::steady_clock.
    std::optional<std::chrono::steady_clock::time_point> ready_at;
    source_presentation_t presentation;
    /// Captured while initializing the capture: always ineligible, even with a representable time.
    bool prefetched_init = false;
    std::shared_ptr<const vrr_clock::proof_t> clock_proof;
    /**
     * The producer's per-frame mapping receipt, stamped with the epoch. Observation evidence only: it
     * is never live authority and never a substitute for the frame's pacing timestamp.
     */
    vrr_clock::source_time_receipt_t source_time;
    /// This capture's read-only observer, retained by accepted images and retired on capture exit.
    std::shared_ptr<const game_mode_adaptive_sync::store_t> host_adaptive_sync;
  };

  struct img_t: std::enable_shared_from_this<img_t> {
  public:
    img_t() = default;

    img_t(img_t &&) = delete;
    img_t(const img_t &) = delete;
    img_t &operator=(img_t &&) = delete;
    img_t &operator=(const img_t &) = delete;

    std::uint8_t *data {};
    std::int32_t width {};
    std::int32_t height {};
    std::int32_t pixel_pitch {};
    std::int32_t row_pitch {};
    mem_type_e native_device_type {mem_type_e::unknown};
    void *native_resource {};
    int native_fd {-1};

    std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
    frame_metadata_t frame_metadata;
    image_provenance_t provenance;

    virtual ~img_t() = default;
  };

  struct sink_t {
    // Play on host PC
    std::string host;

    // On macOS and Windows, it is not possible to create a virtual sink
    // Therefore, it is optional
    struct null_t {
      std::string stereo;
      std::string surround51;
      std::string surround71;
    };

    std::optional<null_t> null;
  };

  /**
   * @brief What encode_device_t::convert() answers for a frame it can never read, when every frame
   *        the same capture hands over after it would arrive the same way.
   *
   * Any other non-zero answer fails that one frame, and the capture thread answers a failed frame by
   * building the session again. A device that cannot read what this capture produces is built again
   * identically and refuses the next frame identically, at whatever rate frames arrive, so this
   * answer ends the stream instead: video's frame converter hands it on as
   * video::convert_session_is_over.
   */
  constexpr int convert_capture_unreadable = -2;

  struct encode_device_t {
    virtual ~encode_device_t() = default;

    virtual int convert(platf::img_t &img) = 0;

    virtual mem_type_e native_output_device_type() const {
      return mem_type_e::unknown;
    }

    virtual void *native_output_resource() const {
      return nullptr;
    }

    virtual int native_output_fd() const {
      return -1;
    }

    video::sunshine_colorspace_t colorspace;

    // Portal SHM CUDA upload is NV12-only; request 8-bit encode when set.
    bool prefer_8bit_encode = false;
    std::optional<SS_HDR_METADATA> hdr_metadata;
  };

  struct avcodec_encode_device_t: encode_device_t {
    void *data {};
    std::optional<int> hardware_device_index;
    AVFrame *frame {};

    int convert(platf::img_t &img) override {
      return -1;
    }

    virtual void apply_colorspace() {
    }

    /**
     * @brief Set the frame to be encoded.
     * @note Implementations must take ownership of 'frame'.
     */
    virtual int set_frame(AVFrame *frame, AVBufferRef *hw_frames_ctx) {
      BOOST_LOG(error) << "Illegal call to hwdevice_t::set_frame(). Did you forget to override it?";
      return -1;
    };

    /**
     * @brief Initialize the hwframes context.
     * @note Implementations may set parameters during initialization of the hwframes context.
     */
    virtual void init_hwframes(AVHWFramesContext *frames) {};

    /**
     * @brief Provides a hook for allow platform-specific code to adjust codec options.
     * @note Implementations may set or modify codec options prior to codec initialization.
     */
    virtual void init_codec_options(AVCodecContext *ctx, AVDictionary **options) {};

    /**
     * @brief Prepare to derive a context.
     * @note Implementations may make modifications required before context derivation
     */
    virtual int prepare_to_derive_context(int hw_device_type) {
      return 0;
    };
  };

  /**
   * @brief Marks a session as PyroWave's, and carries the frame the codec will read.
   *
   * There is no hardware context to hold and no display backend involved: PyroWave takes packed
   * BGRA from host memory, which every capture backend already produces, so this exists to be the
   * type the dispatch recognises rather than to do work. The GPU path will give it something to
   * hold.
   */
  struct pyrowave_encode_device_t: encode_device_t {
    int convert(platf::img_t &img) override {
      // Nothing to convert here: the session reads the frame directly, because frame_t already
      // carries the pointer, the stride and the extent, and copying it once more to satisfy an
      // interface would be a copy per frame for nothing.
      (void) img;
      return 0;
    }
  };

  struct nvenc_encode_device_t: encode_device_t {
    virtual bool init_encoder(const video::config_t &client_config, const video::sunshine_colorspace_t &colorspace) = 0;

    nvenc::nvenc_base *nvenc = nullptr;
  };

  enum class capture_e : int {
    ok,  ///< Success
    reinit,  ///< Need to reinitialize
    timeout,  ///< Timeout
    interrupted,  ///< Capture was interrupted
    error  ///< Error
  };

  enum class capture_failure_e { none, unsupported_hdr_producer_format };

  // A failure belongs to one admitted opening, not the host's future availability. The owner is
  // equality-only; video retains its own mail and must acquire the matching live destination.
  struct capture_failure_t {
    capture_failure_e reason = capture_failure_e::none;
    capture_generation::identity_t generation;
    const void *owner = nullptr;
  };

  /**
   * @brief What a display's initialization opened, named the way the capture setting names backends.
   *
   * Initialization, not proof of frames. Which frames arrive, and how, is read from the frames
   * themselves. Empty until platf::display() returns a display whose initialization succeeded.
   */
  struct capture_route_t {
    /// The backend whose initialization succeeded: kms, wlr, portal, x11, nvfbc or cage.
    std::string opened;
    /// The route inside it. The portal backend names one of the k_capture_route_portal_* routes;
    /// every other backend has one route, named as opened is.
    std::string route;
    /// A k_capture_route_fallback_* id when the route is not the one the capture asked for first.
    /// Empty when it is.
    std::string fallback_reason;

    bool operator==(const capture_route_t &) const = default;
  };

  /// The portal asked xdg-desktop-portal for a ScreenCast.
  constexpr std::string_view k_capture_route_portal_screencast = "portal_screencast";
  /// The portal attached to the PipeWire node gamescope exports, with no ScreenCast.
  constexpr std::string_view k_capture_route_portal_gamescope_node = "portal_gamescope_node";
  /// The portal attached to the PipeWire node of a KWin output session, with no picker.
  constexpr std::string_view k_capture_route_portal_kwin_node = "portal_kwin_node";
  /// The gamescope node was asked for and gamescope exported none.
  constexpr std::string_view k_capture_route_fallback_gamescope_node_missing = "gamescope_node_missing";
  /// The gamescope node was there and capture on it did not start.
  constexpr std::string_view k_capture_route_fallback_gamescope_node_failed = "gamescope_node_failed";
  /// KWin was the compositor and opened no output session for the capture: it withheld its
  /// screencast protocol from Polaris, or the output stream did not start. A compositor that is not
  /// KWin has no KWin output to fall back from, so its ScreenCast carries no fallback.
  constexpr std::string_view k_capture_route_fallback_kwin_node_unavailable = "kwin_node_unavailable";
  /// KWin opened the output session and capture on its node did not start.
  constexpr std::string_view k_capture_route_fallback_kwin_node_failed = "kwin_node_failed";

  class display_t {
  public:
    /**
     * @brief Callback for when a new image is ready.
     * When display has a new image ready or a timeout occurs, this callback will be called with the image.
     * If a frame was captured, frame_captured will be true. If a timeout occurred, it will be false.
     * @retval true On success
     * @retval false On break request
     */
    using push_captured_image_cb_t = std::function<bool(std::shared_ptr<img_t> &&img, bool frame_captured)>;

    /**
     * @brief Get free image from pool.
     * Calls must be synchronized.
     * Blocks until there is free image in the pool or capture is interrupted.
     * @retval true On success, img_out contains free image
     * @retval false When capture has been interrupted, img_out contains nullptr
     */
    using pull_free_image_cb_t = std::function<bool(std::shared_ptr<img_t> &img_out)>;

    display_t() noexcept:
        offset_x {0},
        offset_y {0} {
    }

    /**
     * @brief Capture a frame.
     * @param push_captured_image_cb The callback that is called with captured image,
     * must be called from the same thread as capture()
     * @param pull_free_image_cb Capture backends call this callback to get empty image from the pool.
     * If backend uses multiple threads, calls to this callback must be synchronized.
     * Calls to this callback and push_captured_image_cb must be synchronized as well.
     * @param cursor A pointer to the flag that indicates whether the cursor should be captured as well.
     * @retval capture_e::ok When stopping
     * @retval capture_e::error On error
     * @retval capture_e::reinit When need of reinitialization
     */
    virtual capture_e capture(const push_captured_image_cb_t &push_captured_image_cb, const pull_free_image_cb_t &pull_free_image_cb, bool *cursor) = 0;

    virtual std::shared_ptr<img_t> alloc_img() = 0;

    virtual int dummy_img(img_t *img) = 0;

    // A portal display can fail before a frame while reopening its particular capture generation.
    virtual capture_failure_t capture_failure() const { return {}; }

    // An empty result declines in-process probe reuse. Implementations report
    // the actual connected route; configuration alone cannot establish it.
    virtual std::string encoder_probe_route() const {
      return {};
    }

    /**
     * @brief The connected socket whose peer supplies presentation times, or -1 when there is none.
     *
     * Only a display whose capture_timing names a presentation clock answers. The descriptor stays
     * owned by the display; callers only read socket-peer facts from it.
     */
    virtual int presentation_peer_fd() const {
      return -1;
    }

    /**
     * @brief The authoritative compositor expectation retained when this display connected, or
     *        nullptr. Only a display owned by a frozen private capture generation, connected to that
     *        generation's exact socket, has one; an epoch's clock proof verifies its actual peer
     *        against it. Desktop, KMS, Gamescope, unowned and probe displays never do.
     */
    virtual std::shared_ptr<const vrr_clock::compositor_lease_t> compositor_lease() const {
      return nullptr;
    }

    virtual std::unique_ptr<avcodec_encode_device_t> make_avcodec_encode_device(pix_fmt_e pix_fmt) {
      return nullptr;
    }

    virtual std::unique_ptr<nvenc_encode_device_t> make_nvenc_encode_device(pix_fmt_e pix_fmt) {
      return nullptr;
    }

    virtual bool is_hdr() {
      return false;
    }

    virtual bool get_hdr_metadata(SS_HDR_METADATA &metadata) {
      std::memset(&metadata, 0, sizeof(metadata));
      return false;
    }

    /**
     * @brief Check that a given codec is supported by the display device.
     * @param name The FFmpeg codec name (or similar for non-FFmpeg codecs).
     * @param config The codec configuration.
     * @return `true` if supported, `false` otherwise.
     */
    virtual bool is_codec_supported(std::string_view name, const ::video::config_t &config) {
      return true;
    }

    virtual ~display_t() = default;

    // Offsets for when streaming a specific monitor. By default, they are 0.
    int offset_x, offset_y;
    int env_width, env_height;

    int width, height;

    // The captured screen's size where absolute input places it, in the units offset_x and
    // env_width count in. wlroots and KMS capture on Wayland count the desktop in desktop pixels,
    // logical units times the largest scale among its monitors, where a monitor scaled less than
    // that covers more pixels than its frame has. A capture that leaves them at zero has input map
    // onto the frame, which is right wherever the two sizes are the same.
    int input_width = 0, input_height = 0;

    // Whether absolute input counts each point from the captured screen's corner, offset_x and
    // offset_y. wlroots and KMS capture clear it for a monitor turned a quarter, which keeps the
    // input 1.4.13 gave it: offset_x and offset_y as they were, and every point counted from the
    // desktop's corner, as Linux had it then.
    bool input_counts_from_screen = true;

    /**
     * @brief The captured screen's place and size on the desktop, which absolute input maps onto.
     *        The frame stays in output pixels for capture and encode. A capture whose points count
     *        from the desktop's corner has its place left out.
     */
    touch_port_t screen_on_desktop() const {
      const bool sized = input_width > 0 && input_height > 0;
      return {
        input_counts_from_screen ? offset_x : 0,
        input_counts_from_screen ? offset_y : 0,
        sized ? input_width : width,
        sized ? input_height : height,
      };
    }

    // A capture whose source fits a screen of another shape into the frame itself, bars and all,
    // names that screen here, so absolute input is placed inside the picture rather than across
    // the bars. Zero when the frame is the screen, which is every capture but Game Mode's.
    int scaled_screen_width = 0, scaled_screen_height = 0;

    // Degrees the compositor turns a touch before delivering it, which input turns back: a Steam
    // Deck's gamescope turns touches by its portrait panel's orientation. Zero everywhere else.
    int compositor_touch_turn = 0;

    // What initialization opened. platf::display() fills in what the backend leaves unsaid, once
    // initialization has succeeded, so a display that failed never reports one.
    capture_route_t capture_route;

    // How this display paces capture and where its frames' presentation times come from. Unknown
    // and none unless the backend that opened it knows; nothing is inferred from configuration.
    capture_timing_route_t capture_timing;

  protected:
    // collect capture timing data (at loglevel debug)
    logging::time_delta_periodic_logger sleep_overshoot_logger = {debug, "Frame capture sleep overshoot"};
  };

  class mic_t {
  public:
    virtual capture_e sample(std::vector<float> &frame_buffer) = 0;

    virtual ~mic_t() = default;
  };

  class audio_control_t {
  public:
    virtual int set_sink(const std::string &sink) = 0;

    virtual std::unique_ptr<mic_t> microphone(
      const std::uint8_t *mapping,
      int channels,
      std::uint32_t sample_rate,
      std::uint32_t frame_size,
      const std::string &sink,
      bool host_audio = true
    ) = 0;

    virtual void route_process_audio_to_sink(const std::string &sink) {
    }

    /**
     * @brief Claim `sink` as the system default for the stream session (refcounted).
     * @return 0 on success, non-zero if the claim could not be applied (capture may continue).
     */
    virtual int claim_default_sink(const std::string &sink) {
      return set_sink(sink);
    }

    /**
     * @brief Release one claim; last holder restores the pre-claim default.
     * @return 0 when a claim was released successfully, non-zero if no claim
     *         exists or restore failed. Default is "not implemented" (-1) so
     *         stop_audio_control() falls back to set_sink host restore.
     */
    virtual int release_default_sink() {
      return -1;
    }

    /**
     * @brief Check if the audio sink is available in the system.
     * @param sink Sink to be checked.
     * @returns True if available, false otherwise.
     */
    virtual bool is_sink_available(const std::string &sink) = 0;

    virtual std::optional<sink_t> sink_info() = 0;

    virtual ~audio_control_t() = default;
  };

  void freeInput(void *);

  using input_t = util::safe_ptr<void, freeInput>;

  std::filesystem::path appdata();

  std::string get_mac_address(const std::string_view &address);

  std::string get_local_ip_for_gateway();

  std::string from_sockaddr(const sockaddr *const);
  std::pair<std::uint16_t, std::string> from_sockaddr_ex(const sockaddr *const);

  std::unique_ptr<audio_control_t> audio_control();

  /**
   * @brief Get the display_t instance for the given hwdevice_type.
   * If display_name is empty, use the first monitor that's compatible you can find
   * If you require to use this parameter in a separate thread, make a copy of it.
   * @param display_name The name of the monitor that SHOULD be displayed
   * @param config Stream configuration
   * @return The display_t instance based on hwdevice_type.
   */
  std::shared_ptr<display_t> display(mem_type_e hwdevice_type, const std::string &display_name, const video::config_t &config);

#ifdef __linux__
  // Preserve the cause of this particular open even when no display could be constructed.
  std::shared_ptr<display_t> display(mem_type_e hwdevice_type, const std::string &display_name,
                                    const video::config_t &config, capture_failure_t &failure);
  // Only the selected portal backend needs interactive Desktop preparation.
  bool prepare_desktop_capture(mem_type_e hwdevice_type, const video::config_t &config,
                               std::shared_ptr<void> &preparation);
#endif

  // A list of names of displays accepted as display_name with the mem_type_e
  std::vector<std::string> display_names(mem_type_e hwdevice_type);
#ifdef __linux__
  // Session capture must enumerate through the immutable launch generation;
  // global display configuration may change while a stream is reinitializing.
  std::vector<std::string> display_names(
    mem_type_e hwdevice_type,
    const video::config_t &config
  );
#endif

  /**
   * @brief Check if GPUs/drivers have changed since the last call to this function.
   * @return `true` if a change has occurred or if it is unknown whether a change occurred.
   */
  bool needs_encoder_reenumeration();

  boost::process::v1::child run_command(bool elevated, bool interactive, const std::string &cmd, boost::filesystem::path &working_dir, const boost::process::v1::environment &env, FILE *file, std::error_code &ec, boost::process::v1::group *group);

  /**
   * @brief Run a shell-quoted command line through `/bin/sh -lc`.
   *
   * For detached children that are not launched inside a compositor's own
   * shell (the gamescope private runtime): the command carries shell quoting
   * that a bare exec cannot interpret. Linux only.
   */
  boost::process::v1::child run_command_shell(bool elevated, const std::string &cmd, boost::filesystem::path &working_dir, const boost::process::v1::environment &env, FILE *file, std::error_code &ec, boost::process::v1::group *group);

  /**
   * @brief Re-evaluates capture-source selection from the current in-memory config.
   * Runs at startup and again around session-scoped stream-mode overrides so a
   * per-session mode can cross capture families without a restart (Linux).
   */
  void reevaluate_capture_sources();

#ifdef __linux__
  /**
   * @brief Describe a capture backend substitution, as "requested -> selected".
   * @return Empty when the configured backend was the one actually used.
   */
  std::string capture_backend_substitution_note();

  /**
   * @brief Whether the last capture-source evaluation was built for a different stream mode
   *        or capture setting than the live configuration holds, or none has run.
   */
  bool capture_sources_stale();

  /**
   * @brief Evaluate capture sources again when capture_sources_stale() says so.
   * @return True when an evaluation ran.
   */
  bool reevaluate_capture_sources_if_stale();

  /**
   * @brief Whether a capture request can land on any capture source the last evaluation found.
   * @param requested The backend a generation asks for; empty or "auto" for auto-selection.
   * @param exact_output_owned True when the generation owns an exact output name.
   * @return True when capture could start, and also before any evaluation has run.
   */
  bool capture_request_satisfiable(std::string_view requested, bool exact_output_owned);

  /**
   * @brief The capture backend dispatch would open for a request, for a session whose frames go to
   *        CUDA memory or to anything else.
   * @param requested The backend a generation asks for; empty or "auto" for auto-selection.
   * @param exact_output_owned True when the generation owns an exact output name.
   * @param cuda_memory True for the memory type NVENC reads, which is the only one NvFBC can fill.
   * @return nvfbc, wlr, portal, kms, x11 or none, from the last evaluation; empty before any has run.
   */
  std::string capture_backend_for_request(std::string_view requested, bool exact_output_owned, bool cuda_memory);

  /**
   * @brief The DRM format of the framebuffer KMS capture would read for a display name, asked of the
   *        card without opening a capture or raising a capability.
   * @param display_name A capture display name: empty for the first display, a legacy index, or a
   *        KMS name or alias.
   * @return Empty when no card answers or the name does not pick out one plane.
   */
  std::optional<std::uint32_t> kms_capture_scanout_fourcc(std::string_view display_name);

  #ifdef POLARIS_TESTS
  /// What capture_backend_for_request and kms_capture_scanout_fourcc answer while a test pins them.
  struct capture_route_facts_for_tests_t {
    std::string backend;  ///< the answer for any memory type but CUDA
    std::string encoder_backend;  ///< the answer for CUDA memory
    std::optional<std::uint32_t> scanout_fourcc;
  };

  /// Pin both answers; nullopt restores the real ones.
  void set_capture_route_facts_for_tests(std::optional<capture_route_facts_for_tests_t> facts);
  #endif

  /**
   * @brief The resource limits that stopped Polaris raising its capture, encode
   * and audio thread priority, such as "RLIMIT_RTPRIO=0, RLIMIT_NICE=0".
   * @return Empty unless a worker thread has actually been refused elevation, so
   * a host that never tried reports nothing.
   */
  std::string thread_priority_unavailable_note();

  /**
   * @brief Whether an evaluation ran and found no capture source at all.
   * @return False before any evaluation has run, so this never reports an unlooked-for problem.
   */
  bool capture_sources_missing();

  /**
   * @brief KMS capture was refused during the last evaluation because the
   * binary lacks CAP_SYS_ADMIN, which is one setup-host step away rather than a
   * broken host. Reported by kmsgrab, read by the Doctor.
   */
  bool kms_capture_refused_for_capability();
  void note_kms_capture_refused_for_capability();

  /**
   * @brief The capture backend the last evaluation selected for the configured
   * stream mode: nvfbc, wlr, portal, kms, x11, or none. Empty until an
   * evaluation has run, so anything forecast from it stays silent until the
   * host has actually looked.
   */
  std::string selected_capture_backend();

  #ifdef POLARIS_TESTS
  /// Drive the missing-capture state directly, so the reporting can be tested without a compositor.
  void set_capture_sources_missing_for_tests(bool missing);
  /// Pin the thread-priority note directly; empty clears it.
  void set_thread_priority_unavailable_note_for_tests(std::string note);
  void set_kms_capture_refused_for_tests(bool refused);
  /// Pin the selected backend directly; nullopt restores what the evaluation found.
  void set_selected_capture_backend_for_tests(std::optional<std::string> backend);
  #endif

  #ifdef POLARIS_TESTS
  /// Set the substitution note directly, so the reporting can be tested without a compositor.
  void set_capture_backend_substitution_for_tests(const std::string &note);
  /// Record the live configuration as the one the capture sources were evaluated for.
  void mark_capture_sources_evaluated_for_current_config_for_tests();
  /// Pin capture_request_satisfiable(); nullopt restores the real check.
  void set_capture_request_satisfiable_for_tests(std::optional<bool> satisfiable);
  #endif
#endif

  enum class thread_priority_e : int {
    low,  ///< Low priority
    normal,  ///< Normal priority
    high,  ///< High priority
    critical  ///< Critical priority
  };
  void adjust_thread_priority(thread_priority_e priority);

  // Allow OS-specific actions to be taken to prepare for streaming
  void streaming_will_start();
  void streaming_will_stop();

  void restart();

  /**
   * @brief Set an environment variable.
   * @param name The name of the environment variable.
   * @param value The value to set the environment variable to.
   * @return 0 on success, non-zero on failure.
   */
  int set_env(const std::string &name, const std::string &value);

  /**
   * @brief Unset an environment variable.
   * @param name The name of the environment variable.
   * @return 0 on success, non-zero on failure.
   */
  int unset_env(const std::string &name);

  struct buffer_descriptor_t {
    const char *buffer;
    size_t size;

    // Constructors required for emplace_back() prior to C++20
    buffer_descriptor_t(const char *buffer, size_t size):
        buffer(buffer),
        size(size) {
    }

    buffer_descriptor_t():
        buffer(nullptr),
        size(0) {
    }
  };

  struct batched_send_info_t {
    // Optional headers to be prepended to each packet
    const char *headers;
    size_t header_size;

    // One or more data buffers to use for the payloads
    //
    // NB: Data buffers must be aligned to payload size!
    std::vector<buffer_descriptor_t> &payload_buffers;
    size_t payload_size;

    // The offset (in header+payload message blocks) in the header and payload
    // buffers to begin sending messages from
    size_t block_offset;

    // The number of header+payload message blocks to send
    size_t block_count;

    std::uintptr_t native_socket;
    boost::asio::ip::address &target_address;
    uint16_t target_port;
    boost::asio::ip::address &source_address;

    // Per-session cancellation; the UDP socket is shared by other streams.
    std::shared_ptr<const std::atomic_bool> cancellation;
    bool cancelled() const noexcept {
      return cancellation && cancellation->load(std::memory_order_acquire);
    }

    /**
     * @brief Returns a payload buffer descriptor for the given payload offset.
     * @param offset The offset in the total payload data (bytes).
     * @return Buffer descriptor describing the region at the given offset.
     */
    buffer_descriptor_t buffer_for_payload_offset(ptrdiff_t offset) {
      for (const auto &desc : payload_buffers) {
        if (offset < desc.size) {
          return {
            desc.buffer + offset,
            desc.size - offset,
          };
        } else {
          offset -= desc.size;
        }
      }
      return {};
    }
  };

  bool send_batch(batched_send_info_t &send_info);

  struct send_info_t {
    const char *header;
    size_t header_size;
    const char *payload;
    size_t payload_size;

    std::uintptr_t native_socket;
    boost::asio::ip::address &target_address;
    uint16_t target_port;
    boost::asio::ip::address &source_address;
    std::shared_ptr<const std::atomic_bool> cancellation;
    bool cancelled() const noexcept {
      return cancellation && cancellation->load(std::memory_order_acquire);
    }
  };

  bool send(send_info_t &send_info);

  enum class qos_data_type_e : int {
    audio,  ///< Audio
    video  ///< Video
  };

  /**
   * @brief Enable QoS on the given socket for traffic to the specified destination.
   * @param native_socket The native socket handle.
   * @param address The destination address for traffic sent on this socket.
   * @param port The destination port for traffic sent on this socket.
   * @param data_type The type of traffic sent on this socket.
   * @param dscp_tagging Specifies whether to enable DSCP tagging on outgoing traffic.
   */
  std::unique_ptr<deinit_t> enable_socket_qos(uintptr_t native_socket, boost::asio::ip::address &address, uint16_t port, qos_data_type_e data_type, bool dscp_tagging);

  /**
   * @brief Open a url in the default web browser.
   * @param url The url to open.
   */
  void open_url(const std::string &url);

  /**
   * @brief Attempt to gracefully terminate a process group.
   * @param native_handle The native handle of the process group.
   * @return `true` if termination was successfully requested.
   */
  bool request_process_group_exit(std::uintptr_t native_handle);

  /**
   * @brief Check if a process group still has running children.
   * @param native_handle The native handle of the process group.
   * @return `true` if processes are still running.
   */
  bool process_group_running(std::uintptr_t native_handle);

  input_t input();
  /**
   * @brief Get the current mouse position on screen
   * @param input The input_t instance to use.
   * @return Screen coordinates of the mouse.
   * @examples
   * auto [x, y] = get_mouse_loc(input);
   * @examples_end
   */
  util::point_t get_mouse_loc(input_t &input);
  void move_mouse(input_t &input, int deltaX, int deltaY);

  /**
   * @brief Where a point on the captured screen lies on the desktop absolute input spans.
   *
   * abs_mouse() is given a point counted from the captured screen's corner, and the touch port's
   * offset is that corner on a desktop of one or more screens, counted from the desktop's own.
   * @param touch_port The captured screen's offset, and the desktop's extents.
   * @param x Across the captured screen, in the desktop's units.
   * @param y Down the captured screen, in the desktop's units.
   * @return The point on the desktop.
   */
  inline std::pair<float, float> point_on_desktop(const touch_port_t &touch_port, float x, float y) {
    return {x + static_cast<float>(touch_port.offset_x), y + static_cast<float>(touch_port.offset_y)};
  }

  void abs_mouse(input_t &input, const touch_port_t &touch_port, float x, float y);
  void button_mouse(input_t &input, int button, bool release);
  void scroll(input_t &input, int distance);
  void hscroll(input_t &input, int distance);
  void keyboard_update(input_t &input, uint16_t modcode, bool release, uint8_t flags);
#ifdef __linux__
  void prepare_x11_mirror_keyboard(input_t &input);
#endif
  void gamepad_update(input_t &input, int nr, const gamepad_state_t &gamepad_state);
  void unicode(input_t &input, char *utf8, int size);

  typedef deinit_t client_input_t;

  /**
   * @brief Allocate a context to store per-client input data.
   * @param input The global input context.
   * @return A unique pointer to a per-client input data context.
   */
  std::unique_ptr<client_input_t> allocate_client_input_context(input_t &input);

  /**
   * @brief Send a touch event to the OS.
   * @param input The client-specific input context.
   * @param touch_port The current viewport for translating to screen coordinates.
   * @param touch The touch event.
   */
  void touch_update(client_input_t *input, const touch_port_t &touch_port, const touch_input_t &touch);

  /**
   * @brief Send a pen event to the OS.
   * @param input The client-specific input context.
   * @param touch_port The current viewport for translating to screen coordinates.
   * @param pen The pen event.
   */
  void pen_update(client_input_t *input, const touch_port_t &touch_port, const pen_input_t &pen);

  /**
   * @brief Send a gamepad touch event to the OS.
   * @param input The global input context.
   * @param touch The touch event.
   */
  void gamepad_touch(input_t &input, const gamepad_touch_t &touch);

  /**
   * @brief Send a gamepad motion event to the OS.
   * @param input The global input context.
   * @param motion The motion event.
   */
  void gamepad_motion(input_t &input, const gamepad_motion_t &motion);

  /**
   * @brief Send a gamepad battery event to the OS.
   * @param input The global input context.
   * @param battery The battery event.
   */
  void gamepad_battery(input_t &input, const gamepad_battery_t &battery);

  /**
   * @brief Create a new virtual gamepad.
   * @param input The global input context.
   * @param id The gamepad ID.
   * @param metadata Controller metadata from client (empty if none provided).
   * @param feedback_queue The queue for posting messages back to the client.
   * @return 0 on success.
   */
  int alloc_gamepad(input_t &input, const gamepad_id_t &id, const gamepad_arrival_t &metadata, feedback_queue_t feedback_queue);
  void rebind_gamepad_feedback(input_t &input, int nr, feedback_queue_t feedback_queue);
  void free_gamepad(input_t &input, int nr);

  /**
   * @brief Get the supported platform capabilities to advertise to the client.
   * @return Capability flags.
   */
  platform_caps::caps_t get_capabilities();

#define SERVICE_NAME "Apollo"
#define SERVICE_TYPE "_nvstream._tcp"

  namespace publish {
    [[nodiscard]] std::unique_ptr<deinit_t> start();
  }

  [[nodiscard]] std::unique_ptr<deinit_t> init();

  /**
   * @brief Returns the current computer name in UTF-8.
   * @return Computer name or a placeholder upon failure.
   */
  std::string get_host_name();

  /**
   * @brief Gets the supported gamepads for this platform backend.
   * @details This may be called prior to `platf::input()`!
   * @param input Pointer to the platform's `input_t` or `nullptr`.
   * @return Vector of gamepad options and status.
   */
  std::vector<supported_gamepad_t> &supported_gamepads(input_t *input);

  struct high_precision_timer: private boost::noncopyable {
    virtual ~high_precision_timer() = default;

    /**
     * @brief Sleep for the duration
     * @param duration Sleep duration
     */
    virtual void sleep_for(const std::chrono::nanoseconds &duration) = 0;

    /**
     * @brief Check if platform-specific timer backend has been initialized successfully
     * @return `true` on success, `false` on error
     */
    virtual operator bool() = 0;
  };

  /**
   * @brief Create platform-specific timer capable of high-precision sleep
   * @return A unique pointer to timer
   */
  std::unique_ptr<high_precision_timer> create_high_precision_timer();

  std::string
  get_clipboard();

  bool
  set_clipboard(const std::string& content);

}  // namespace platf
