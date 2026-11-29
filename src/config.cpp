/**
 * @file src/config.cpp
 * @brief Definitions for the configuration of Sunshine.
 */
// standard includes
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <boost/filesystem.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <nlohmann/json.hpp>

// local includes
#include "config.h"
#include "configuration_store.h"
#include "confighttp_validation.h"
#include "entry_handler.h"
#include "file_handler.h"
#include "logging.h"
#include "nvhttp.h"
#include "platform/common.h"
#include "private_state_file.h"
#include "rtsp.h"
#include "video.h"
#include "utility.h"

#ifdef __linux__
  #include "platform/linux/executable_path.h"
  #include "platform/linux/stream_display_policy.h"
#endif

#ifdef _WIN32
  #include <shellapi.h>
  #include "platform/windows/utils.h"
#else
  #include <cerrno>
  #include <cstring>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

#if !defined(__ANDROID__) && !defined(__APPLE__)
  // For NVENC legacy constants
  #include <ffnvcodec/nvEncodeAPI.h>
#endif

namespace fs = std::filesystem;
using namespace std::literals;

#define CA_DIR "credentials"
#define PRIVATE_KEY_FILE CA_DIR "/cakey.pem"
#define CERTIFICATE_FILE CA_DIR "/cacert.pem"

#define APPS_JSON_PATH platf::appdata().string() + "/apps.json"

namespace config {
  bool is_sensitive_config_key(std::string_view name) {
    static constexpr std::array sensitive_markers {
      "api_key"sv,
      "secret"sv,
      "password"sv,
      "token"sv,
      "credential"sv,
      "passphrase"sv,
      "cookie"sv,
    };

    return std::ranges::any_of(sensitive_markers, [name](const auto marker) {
      return name.find(marker) != std::string_view::npos;
    });
  }

  std::string redact_config_value(std::string_view name, std::string_view value) {
    if (!is_sensitive_config_key(name)) {
      return std::string {value};
    }

    return value.empty() ? "(empty)"s : "[redacted]"s;
  }

  namespace nv {

    nvenc::nvenc_two_pass twopass_from_view(const ::std::string_view &preset) {
      if (preset == "disabled") {
        return nvenc::nvenc_two_pass::disabled;
      }
      if (preset == "quarter_res") {
        return nvenc::nvenc_two_pass::quarter_resolution;
      }
      if (preset == "full_res") {
        return nvenc::nvenc_two_pass::full_resolution;
      }
      BOOST_LOG(warning) << "config: unknown nvenc_twopass value: " << preset;
      return nvenc::nvenc_two_pass::quarter_resolution;
    }

    nvenc::nvenc_split_encode_mode split_encode_mode_from_view(const ::std::string_view &mode) {
      if (mode == "disabled") {
        return nvenc::nvenc_split_encode_mode::disabled;
      }
      if (mode == "auto") {
        return nvenc::nvenc_split_encode_mode::auto_mode;
      }
      if (mode == "forced") {
        return nvenc::nvenc_split_encode_mode::forced;
      }
      if (mode == "2") {
        return nvenc::nvenc_split_encode_mode::two_way;
      }
      if (mode == "3") {
        return nvenc::nvenc_split_encode_mode::three_way;
      }
      BOOST_LOG(warning) << "config: unknown nvenc_split_encode_mode value: " << mode;
      return nvenc::nvenc_split_encode_mode::disabled;
    }

  }  // namespace nv

  std::string back_button_timeout_warning(int timeout_ms) {
    // Negative disables the emulation entirely, which is the default and the
    // documented way to turn it off.
    if (timeout_ms < 0 || timeout_ms >= back_button_emulated_press_ms) {
      return {};
    }

    std::ostringstream advice;
    advice << "config: back_button_timeout is "sv << timeout_ms
           << " milliseconds, which is shorter than the "sv << back_button_emulated_press_ms
           << "ms Home press it emulates. Back/Select will be released and turned into Home on "sv
           << "essentially every press, so the button will look broken rather than misconfigured."sv;

    // The overwhelmingly likely cause is seconds entered where milliseconds
    // were meant, and naming the exact replacement value is cheaper than
    // leaving somebody to work it out from an evtest trace.
    if (timeout_ms > 0) {
      advice << " If you meant "sv << timeout_ms << " second"sv << (timeout_ms == 1 ? "" : "s")
             << ", use "sv << timeout_ms * 1000 << '.';
    }

    advice << " Use -1 to disable Home emulation."sv;
    return advice.str();
  }

  std::string retired_adaptive_bitrate_max_warning(const std::unordered_map<std::string, std::string> &vars) {
    const auto it = vars.find("adaptive_bitrate_max");
    if (it == vars.end()) {
      return {};
    }

    std::ostringstream advice;
    advice << "config: adaptive_bitrate_max = "sv << it->second
           << " no longer limits a stream's bitrate. Live Tuning and Doctor lower a stream from the bitrate "sv
           << "its client asked for and bring it back no higher, except that a request below "sv
           << "adaptive_bitrate_min starts at that floor, and Doctor may raise a PyroWave stream short of "sv
           << "bits above its request. To cap every stream, set max_bitrate instead. "sv
           << "adaptive_bitrate_max can be removed from the settings file."sv;
    return advice.str();
  }

  namespace amd {
#if !defined(_WIN32) || defined(DOXYGEN)
  // values accurate as of 27/12/2022, but aren't strictly necessary for MacOS build
  #define AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED 100
  #define AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_QUALITY 30
  #define AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_BALANCED 70
  #define AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED 10
  #define AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY 0
  #define AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED 5
  #define AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED 1
  #define AMF_VIDEO_ENCODER_QUALITY_PRESET_QUALITY 2
  #define AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED 0
  #define AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CONSTANT_QP 0
  #define AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CBR 3
  #define AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR 2
  #define AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR 1
  #define AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP 0
  #define AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR 3
  #define AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR 2
  #define AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR 1
  #define AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP 0
  #define AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR 1
  #define AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR 2
  #define AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR 3
  #define AMF_VIDEO_ENCODER_AV1_USAGE_TRANSCODING 0
  #define AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY 1
  #define AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY 2
  #define AMF_VIDEO_ENCODER_AV1_USAGE_WEBCAM 3
  #define AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY_HIGH_QUALITY 5
  #define AMF_VIDEO_ENCODER_HEVC_USAGE_TRANSCODING 0
  #define AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY 1
  #define AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY 2
  #define AMF_VIDEO_ENCODER_HEVC_USAGE_WEBCAM 3
  #define AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY_HIGH_QUALITY 5
  #define AMF_VIDEO_ENCODER_USAGE_TRANSCODING 0
  #define AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY 1
  #define AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY 2
  #define AMF_VIDEO_ENCODER_USAGE_WEBCAM 3
  #define AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY_HIGH_QUALITY 5
  #define AMF_VIDEO_ENCODER_UNDEFINED 0
  #define AMF_VIDEO_ENCODER_CABAC 1
  #define AMF_VIDEO_ENCODER_CALV 2
#else
  #ifdef _GLIBCXX_USE_C99_INTTYPES
    #undef _GLIBCXX_USE_C99_INTTYPES
  #endif
  #include <AMF/components/VideoEncoderAV1.h>
  #include <AMF/components/VideoEncoderHEVC.h>
  #include <AMF/components/VideoEncoderVCE.h>
#endif

    enum class quality_av1_e : int {
      speed = AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_SPEED,  ///< Speed preset
      quality = AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_QUALITY,  ///< Quality preset
      balanced = AMF_VIDEO_ENCODER_AV1_QUALITY_PRESET_BALANCED  ///< Balanced preset
    };

    enum class quality_hevc_e : int {
      speed = AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_SPEED,  ///< Speed preset
      quality = AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_QUALITY,  ///< Quality preset
      balanced = AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED  ///< Balanced preset
    };

    enum class quality_h264_e : int {
      speed = AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED,  ///< Speed preset
      quality = AMF_VIDEO_ENCODER_QUALITY_PRESET_QUALITY,  ///< Quality preset
      balanced = AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED  ///< Balanced preset
    };

    enum class rc_av1_e : int {
      cbr = AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CBR,  ///< CBR
      cqp = AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CONSTANT_QP,  ///< CQP
      vbr_latency = AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR,  ///< VBR with latency constraints
      vbr_peak = AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR  ///< VBR with peak constraints
    };

    enum class rc_hevc_e : int {
      cbr = AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR,  ///< CBR
      cqp = AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CONSTANT_QP,  ///< CQP
      vbr_latency = AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR,  ///< VBR with latency constraints
      vbr_peak = AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR  ///< VBR with peak constraints
    };

    enum class rc_h264_e : int {
      cbr = AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR,  ///< CBR
      cqp = AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CONSTANT_QP,  ///< CQP
      vbr_latency = AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR,  ///< VBR with latency constraints
      vbr_peak = AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR  ///< VBR with peak constraints
    };

    enum class usage_av1_e : int {
      transcoding = AMF_VIDEO_ENCODER_AV1_USAGE_TRANSCODING,  ///< Transcoding preset
      webcam = AMF_VIDEO_ENCODER_AV1_USAGE_WEBCAM,  ///< Webcam preset
      lowlatency_high_quality = AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY_HIGH_QUALITY,  ///< Low latency high quality preset
      lowlatency = AMF_VIDEO_ENCODER_AV1_USAGE_LOW_LATENCY,  ///< Low latency preset
      ultralowlatency = AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY  ///< Ultra low latency preset
    };

    enum class usage_hevc_e : int {
      transcoding = AMF_VIDEO_ENCODER_HEVC_USAGE_TRANSCODING,  ///< Transcoding preset
      webcam = AMF_VIDEO_ENCODER_HEVC_USAGE_WEBCAM,  ///< Webcam preset
      lowlatency_high_quality = AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY_HIGH_QUALITY,  ///< Low latency high quality preset
      lowlatency = AMF_VIDEO_ENCODER_HEVC_USAGE_LOW_LATENCY,  ///< Low latency preset
      ultralowlatency = AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY  ///< Ultra low latency preset
    };

    enum class usage_h264_e : int {
      transcoding = AMF_VIDEO_ENCODER_USAGE_TRANSCODING,  ///< Transcoding preset
      webcam = AMF_VIDEO_ENCODER_USAGE_WEBCAM,  ///< Webcam preset
      lowlatency_high_quality = AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY_HIGH_QUALITY,  ///< Low latency high quality preset
      lowlatency = AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY,  ///< Low latency preset
      ultralowlatency = AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY  ///< Ultra low latency preset
    };

    enum coder_e : int {
      _auto = AMF_VIDEO_ENCODER_UNDEFINED,  ///< Auto
      cabac = AMF_VIDEO_ENCODER_CABAC,  ///< CABAC
      cavlc = AMF_VIDEO_ENCODER_CALV  ///< CAVLC
    };

    template<class T>
    ::std::optional<int> quality_from_view(const ::std::string_view &quality_type, const ::std::optional<int>(&original)) {
#define _CONVERT_(x) \
  if (quality_type == #x##sv) \
  return (int) T::x
      _CONVERT_(balanced);
      _CONVERT_(quality);
      _CONVERT_(speed);
#undef _CONVERT_
      return original;
    }

    template<class T>
    ::std::optional<int> rc_from_view(const ::std::string_view &rc, const ::std::optional<int>(&original)) {
#define _CONVERT_(x) \
  if (rc == #x##sv) \
  return (int) T::x
      _CONVERT_(cbr);
      _CONVERT_(cqp);
      _CONVERT_(vbr_latency);
      _CONVERT_(vbr_peak);
#undef _CONVERT_
      return original;
    }

    template<class T>
    ::std::optional<int> usage_from_view(const ::std::string_view &usage, const ::std::optional<int>(&original)) {
#define _CONVERT_(x) \
  if (usage == #x##sv) \
  return (int) T::x
      _CONVERT_(lowlatency);
      _CONVERT_(lowlatency_high_quality);
      _CONVERT_(transcoding);
      _CONVERT_(ultralowlatency);
      _CONVERT_(webcam);
#undef _CONVERT_
      return original;
    }

    int coder_from_view(const ::std::string_view &coder) {
      if (coder == "auto"sv) {
        return _auto;
      }
      if (coder == "cabac"sv || coder == "ac"sv) {
        return cabac;
      }
      if (coder == "cavlc"sv || coder == "vlc"sv) {
        return cavlc;
      }

      return _auto;
    }
  }  // namespace amd

  namespace qsv {
    enum preset_e : int {
      veryslow = 1,  ///< veryslow preset
      slower = 2,  ///< slower preset
      slow = 3,  ///< slow preset
      medium = 4,  ///< medium preset
      fast = 5,  ///< fast preset
      faster = 6,  ///< faster preset
      veryfast = 7  ///< veryfast preset
    };

    enum cavlc_e : int {
      _auto = false,  ///< Auto
      enabled = true,  ///< Enabled
      disabled = false  ///< Disabled
    };

    ::std::optional<int> preset_from_view(const ::std::string_view &preset) {
#define _CONVERT_(x) \
  if (preset == #x##sv) \
  return x
      _CONVERT_(veryslow);
      _CONVERT_(slower);
      _CONVERT_(slow);
      _CONVERT_(medium);
      _CONVERT_(fast);
      _CONVERT_(faster);
      _CONVERT_(veryfast);
#undef _CONVERT_
      return std::nullopt;
    }

    ::std::optional<int> coder_from_view(const ::std::string_view &coder) {
      if (coder == "auto"sv) {
        return _auto;
      }
      if (coder == "cabac"sv || coder == "ac"sv) {
        return disabled;
      }
      if (coder == "cavlc"sv || coder == "vlc"sv) {
        return enabled;
      }
      return std::nullopt;
    }

  }  // namespace qsv

  namespace vt {

    enum coder_e : int {
      _auto = 0,  ///< Auto
      cabac,  ///< CABAC
      cavlc  ///< CAVLC
    };

    int coder_from_view(const ::std::string_view &coder) {
      if (coder == "auto"sv) {
        return _auto;
      }
      if (coder == "cabac"sv || coder == "ac"sv) {
        return cabac;
      }
      if (coder == "cavlc"sv || coder == "vlc"sv) {
        return cavlc;
      }

      return -1;
    }

    int allow_software_from_view(const ::std::string_view &software) {
      if (software == "allowed"sv || software == "forced") {
        return 1;
      }

      return 0;
    }

    int force_software_from_view(const ::std::string_view &software) {
      if (software == "forced") {
        return 1;
      }

      return 0;
    }

    int rt_from_view(const ::std::string_view &rt) {
      if (rt == "disabled" || rt == "off" || rt == "0") {
        return 0;
      }

      return 1;
    }

  }  // namespace vt

  namespace sw {
    int svtav1_preset_from_view(const ::std::string_view &preset) {
#define _CONVERT_(x, y) \
  if (preset == #x##sv) \
  return y
      _CONVERT_(veryslow, 1);
      _CONVERT_(slower, 2);
      _CONVERT_(slow, 4);
      _CONVERT_(medium, 5);
      _CONVERT_(fast, 7);
      _CONVERT_(faster, 9);
      _CONVERT_(veryfast, 10);
      _CONVERT_(superfast, 11);
      _CONVERT_(ultrafast, 12);
#undef _CONVERT_
      return 11;  // Default to superfast
    }
  }  // namespace sw

  namespace dd {
    video_t::dd_t::config_option_e config_option_from_view(const ::std::string_view value) {
#define _CONVERT_(x) \
  if (value == #x##sv) \
  return video_t::dd_t::config_option_e::x
      _CONVERT_(disabled);
      _CONVERT_(verify_only);
      _CONVERT_(ensure_active);
      _CONVERT_(ensure_primary);
      _CONVERT_(ensure_only_display);
#undef _CONVERT_
      return video_t::dd_t::config_option_e::disabled;  // Default to this if value is invalid
    }

    video_t::dd_t::resolution_option_e resolution_option_from_view(const ::std::string_view value) {
#define _CONVERT_2_ARG_(str, val) \
  if (value == #str##sv) \
  return video_t::dd_t::resolution_option_e::val
#define _CONVERT_(x) _CONVERT_2_ARG_(x, x)
      _CONVERT_(disabled);
      _CONVERT_2_ARG_(auto, automatic);
      _CONVERT_(manual);
#undef _CONVERT_
#undef _CONVERT_2_ARG_
      return video_t::dd_t::resolution_option_e::disabled;  // Default to this if value is invalid
    }

    video_t::dd_t::refresh_rate_option_e refresh_rate_option_from_view(const ::std::string_view value) {
#define _CONVERT_2_ARG_(str, val) \
  if (value == #str##sv) \
  return video_t::dd_t::refresh_rate_option_e::val
#define _CONVERT_(x) _CONVERT_2_ARG_(x, x)
      _CONVERT_(disabled);
      _CONVERT_2_ARG_(auto, automatic);
      _CONVERT_(manual);
#undef _CONVERT_
#undef _CONVERT_2_ARG_
      return video_t::dd_t::refresh_rate_option_e::disabled;  // Default to this if value is invalid
    }

    video_t::dd_t::hdr_option_e hdr_option_from_view(const ::std::string_view value) {
#define _CONVERT_2_ARG_(str, val) \
  if (value == #str##sv) \
  return video_t::dd_t::hdr_option_e::val
#define _CONVERT_(x) _CONVERT_2_ARG_(x, x)
      _CONVERT_(disabled);
      _CONVERT_2_ARG_(auto, automatic);
#undef _CONVERT_
#undef _CONVERT_2_ARG_
      return video_t::dd_t::hdr_option_e::disabled;  // Default to this if value is invalid
    }

    video_t::dd_t::mode_remapping_t mode_remapping_from_view(const ::std::string_view value) {
      const auto parse_entry_list {[](const auto &entry_list, auto &output_field) {
        for (auto &[_, entry] : entry_list) {
          auto requested_resolution = entry.template get_optional<std::string>("requested_resolution"s);
          auto requested_fps = entry.template get_optional<std::string>("requested_fps"s);
          auto final_resolution = entry.template get_optional<std::string>("final_resolution"s);
          auto final_refresh_rate = entry.template get_optional<std::string>("final_refresh_rate"s);

          output_field.push_back(video_t::dd_t::mode_remapping_entry_t {requested_resolution.value_or(""), requested_fps.value_or(""), final_resolution.value_or(""), final_refresh_rate.value_or("")});
        }
      }};

      // We need to add a wrapping object to make it valid JSON, otherwise ptree cannot parse it.
      std::stringstream json_stream;
      json_stream << "{\"dd_mode_remapping\":" << value << "}";

      boost::property_tree::ptree json_tree;
      boost::property_tree::read_json(json_stream, json_tree);

      video_t::dd_t::mode_remapping_t output;
      parse_entry_list(json_tree.get_child("dd_mode_remapping.mixed"), output.mixed);
      parse_entry_list(json_tree.get_child("dd_mode_remapping.resolution_only"), output.resolution_only);
      parse_entry_list(json_tree.get_child("dd_mode_remapping.refresh_rate_only"), output.refresh_rate_only);

      return output;
    }
  }  // namespace dd

  namespace {
    // Shared by startup parsing and the reload after a console save, so both
    // start from the same values.
    const video_t::ai_optimizer_t ai_optimizer_defaults {
      false,  // enabled
      "anthropic",  // provider
      {},  // model
      {},  // auth_mode
      {},  // api_key
      {},  // base_url
      false,  // use_subscription
      {},  // codex_home
      5000,  // timeout_ms
      168,  // cache_ttl_hours (1 week)
    };

    std::mutex steamgriddb_api_key_mutex;
    std::mutex trusted_network_mutex;
    // What parse() read from the configuration file, before command line overrides.
    std::mutex loaded_config_file_mutex;
    std::optional<std::unordered_map<std::string, std::string>> loaded_config_file;
  }  // namespace

  video_t video {
    true, // limit_framerate
    false, // double_refreshrate

    24,  // qp (lower = better quality, 24 is visually superior with negligible perf cost on modern GPUs)

    0,  // hevc_mode
    0,  // av1_mode
    2,  // hdr_mode (2 = always)
    3,  // nvenc_tune (3 = ultra low latency)

    4,  // min_threads (better utilization on modern multi-core CPUs)
    {
      "superfast"s,  // preset
      "zerolatency"s,  // tune
      11,  // superfast
    },  // software

    {},  // nv
    true,  // nv_realtime_hags
    true,  // nv_opengl_vulkan_on_dxgi
    true,  // nv_sunshine_high_power_mode
    {},  // nv_legacy

    {
      qsv::medium,  // preset
      qsv::_auto,  // cavlc
      false,  // slow_hevc
    },  // qsv

    {
      (int) amd::usage_h264_e::ultralowlatency,  // usage (h264)
      (int) amd::usage_hevc_e::ultralowlatency,  // usage (hevc)
      (int) amd::usage_av1_e::ultralowlatency,  // usage (av1)
      (int) amd::rc_h264_e::vbr_latency,  // rate control (h264)
      (int) amd::rc_hevc_e::vbr_latency,  // rate control (hevc)
      (int) amd::rc_av1_e::vbr_latency,  // rate control (av1)
      0,  // enforce_hrd
      (int) amd::quality_h264_e::balanced,  // quality (h264)
      (int) amd::quality_hevc_e::balanced,  // quality (hevc)
      (int) amd::quality_av1_e::balanced,  // quality (av1)
      0,  // preanalysis
      1,  // vbaq
      (int) amd::coder_e::_auto,  // coder
    },  // amd

    {
      0,
      0,
      1,
      -1,
    },  // vt

    {
      false,  // strict_rc_buffer
    },  // vaapi

    {
      2,  // tune (low latency)
      2,  // rc_mode (CBR)
      0,  // quality (driver default)
    },  // vk

    {},  // capture
    {},  // encoder
    {},  // adapter_name
    {},  // output_name

    {
      video_t::dd_t::config_option_e::disabled,  // configuration_option
      video_t::dd_t::resolution_option_e::automatic,  // resolution_option
      {},  // manual_resolution
      video_t::dd_t::refresh_rate_option_e::automatic,  // refresh_rate_option
      {},  // manual_refresh_rate
      video_t::dd_t::hdr_option_e::automatic,  // hdr_option
      3s,  // config_revert_delay
      {},  // config_revert_on_disconnect
      {},  // mode_remapping
      {}  // wa
    },  // display_device

    {
      true,    // adaptive_bitrate.enabled (on from 1.5.0; migrate_live_tuning_default covers older files)
      2000,    // adaptive_bitrate.min_bitrate_kbps (2 Mbps floor)
      100000,  // adaptive_bitrate.max_bitrate_kbps (read, but never cuts a client's own bitrate)
    },  // adaptive_bitrate

    0,  // max_bitrate
    0,  // minimum_fps_target (0 = framerate)

    0,  // color_range (0 = client decides, 1 = force limited, 2 = force full)

    {
      {},     // linux_display.streaming_output (empty = disabled)
      {},     // linux_display.primary_output (empty = disabled)
      false,  // linux_display.auto_manage_displays
      false,  // linux_display.use_cage_compositor
      false,  // linux_display.headless_mode
      false,  // linux_display.prefer_gpu_native_capture
      false,  // linux_display.capture_profile
      0,      // linux_display.headless_max_refresh_rate (0 = built-in default)
      {},     // linux_display.stream_mode (empty = derive from legacy booleans)
      "labwc",  // linux_display.private_runtime
      "privacy",  // linux_display.headless_swap_mode
      {},  // linux_display.saved_streaming_output (copied from linux_streaming_output on parse)
      "auto",  // linux_display.virtual_display_backend
    },  // linux_display

    "1920x1080x60",  // fallback_mode
    {},  // display_plan (empty = mode set manually)
    false, // isolated Display
    false, // ignore_encoder_probe_failure
    false, // browser_streaming

    ai_optimizer_defaults,  // ai_optimizer
  };

  audio_t audio {
    {},  // audio_sink
    {},  // virtual_sink
    true,  // stream audio
    true,  // install_steam_drivers
    true, // keep_sink_default
    true, // auto_capture
  };

  stream_t stream {
    10s,  // ping_timeout
    300s,  // disconnect_resume_timeout

    APPS_JSON_PATH,

    10,  // fecPercentage (10% is sufficient for wired LAN, saves bandwidth)

    ENCRYPTION_MODE_NEVER,  // lan_encryption_mode
    ENCRYPTION_MODE_OPPORTUNISTIC,  // wan_encryption_mode

    2,  // max_sessions (default 2 — allows a second viewer on the same stream)

    false,  // wire_pacing (experimental, off by default)
    200,  // wire_pacing_headroom (percent of the session's negotiated total)
  };

  nvhttp_t nvhttp {
    "lan",  // origin web manager

    PRIVATE_KEY_FILE,
    CERTIFICATE_FILE,

    platf::get_host_name(),  // sunshine_name,
    "polaris_state.json"s,  // file_state
    {},  // external_ip
    {},  // trusted_subnets
    false,  // trusted_subnet_auto_pairing
  };

  multiseat_t multiseat;

  input_t input {
    {
      {0x10, 0xA0},
      {0x11, 0xA2},
      {0x12, 0xA4},
    },
    -1ms,  // back_button_timeout
    500ms,  // key_repeat_delay
    std::chrono::duration<double> {1 / 24.9},  // key_repeat_period

    {
      platf::supported_gamepads(nullptr).front().name.data(),
      platf::supported_gamepads(nullptr).front().name.size(),
    },  // Default gamepad
    true,  // back as touchpad click enabled (manual DS4 only)
    true,  // client gamepads with motion events are emulated as DS4
    true,  // client gamepads with touchpads are emulated as DS4
    true,  // ds5_inputtino_randomize_mac
    true,  // headless_gamepad_isolation
    false,  // client_gamepad_seat_isolation
    false,  // client_keyboard_mouse_seat_isolation
    false,  // multiseat_moonlight_input

    true,  // keyboard enabled
    true,  // mouse enabled
    default_mouse_cursor_visible,  // mouse cursor visible in stream
    true,  // controller enabled
    true,  // always send scancodes
    true,  // high resolution scrolling
    true,  // native pen/touch support
    false, // enable input only mode
    true, // forward_rumble
  };

  sunshine_t sunshine {
    false, // hide_tray_controls
    true, // enable_pairing
    true, // enable_discovery
    false, // envvar_compatibility_mode
    "en",  // locale
    2,  // min_log_level
    0,  // flags
    {},  // User file
    {},  // Username
    {},  // Password
    {},  // Password Salt
    {},  // Password hash scheme
    {},  // API key
    {},  // SteamGridDB API key
    platf::appdata().string() + "/polaris.conf",  // config file
    {},  // cmd args
    47989,  // Base port number
    "ipv4",  // Address family
    platf::appdata().string() + "/polaris.log",  // log file
    false,  // notify_pre_releases
    false,  // legacy_ordering
    true,  // system_tray
    true,  // beat_times_lookup
    {},  // prep commands
    {},  // state commands
    {},  // server commands
    false,  // benchmark_mode_enabled
    false,  // host_sleep_enabled
    false,  // keep_desktop_steam_running
  };

  recording_t recording {
    false,  // enabled
    false,  // replay_buffer
    {},     // output_dir (empty = appdata/recordings)
    5,      // replay_buffer_minutes
  };

  bool endline(char ch) {
    return ch == '\r' || ch == '\n';
  }

  bool space_tab(char ch) {
    return ch == ' ' || ch == '\t';
  }

  bool whitespace(char ch) {
    return space_tab(ch) || endline(ch);
  }

  std::string to_string(const char *begin, const char *end) {
    std::string result;

    KITTY_WHILE_LOOP(auto pos = begin, pos != end, {
      auto comment = std::find(pos, end, '#');
      auto endl = std::find_if(comment, end, endline);

      result.append(pos, comment);

      pos = endl;
    })

    return result;
  }

  template<class It>
  It skip_list(It skipper, It end) {
    int stack = 1;
    while (skipper != end && stack) {
      if (*skipper == '[') {
        ++stack;
      }
      if (*skipper == ']') {
        --stack;
      }

      ++skipper;
    }

    return skipper;
  }

  std::pair<
    ::std::string_view::const_iterator,
    ::std::optional<std::pair<std::string, std::string>>>
    parse_option(::std::string_view::const_iterator begin, ::std::string_view::const_iterator end) {
    begin = std::find_if_not(begin, end, whitespace);
    auto endl = std::find_if(begin, end, endline);
    auto endc = std::find(begin, endl, '#');
    endc = std::find_if(std::make_reverse_iterator(endc), std::make_reverse_iterator(begin), std::not_fn(whitespace)).base();

    auto eq = std::find(begin, endc, '=');
    if (eq == endc || eq == begin) {
      return std::make_pair(endl, std::nullopt);
    }

    auto end_name = std::find_if_not(std::make_reverse_iterator(eq), std::make_reverse_iterator(begin), space_tab).base();
    auto begin_val = std::find_if_not(eq + 1, endc, space_tab);

    if (begin_val == endc) {
      return std::make_pair(endl, std::nullopt);
    }

    // Lists might contain newlines
    if (*begin_val == '[') {
      endl = skip_list(begin_val + 1, end);

      // Check if we reached the end of the file without finding a closing bracket
      // We know we have a valid closing bracket if:
      // 1. We didn't reach the end, or
      // 2. We reached the end but the last character was the matching closing bracket
      if (endl == end && end == begin_val + 1) {
        BOOST_LOG(warning) << "config: Missing ']' in config option: " << to_string(begin, end_name);
        return std::make_pair(endl, std::nullopt);
      }
    }

    return std::make_pair(
      endl,
      std::make_pair(to_string(begin, end_name), to_string(begin_val, endl))
    );
  }

  std::unordered_map<std::string, std::string> parse_config(const ::std::string_view &file_content) {
    std::unordered_map<std::string, std::string> vars;

    auto pos = std::begin(file_content);
    auto end = std::end(file_content);

    while (pos < end) {
      // auto newline = std::find_if(pos, end, [](auto ch) { return ch == '\n' || ch == '\r'; });
      TUPLE_2D(endl, var, parse_option(pos, end));

      pos = endl;
      if (pos != end) {
        pos += (*pos == '\r') ? 2 : 1;
      }

      if (!var) {
        continue;
      }

      vars.emplace(std::move(*var));
    }

    return vars;
  }

  void string_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input) {
    auto it = vars.find(name);
    if (it == std::end(vars)) {
      return;
    }

    input = std::move(it->second);

    vars.erase(it);
  }

  template<typename T, typename F>
  void generic_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, T &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  void string_restricted_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input, const std::vector<::std::string_view> &allowed_vals) {
    std::string temp;
    string_f(vars, name, temp);

    for (auto &allowed_val : allowed_vals) {
      if (temp == allowed_val) {
        input = std::move(temp);
        return;
      }
    }
  }

  void path_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, fs::path &input) {
    // appdata needs to be retrieved once only
    static auto appdata = platf::appdata();

    std::string temp;
    string_f(vars, name, temp);

    if (!temp.empty()) {
      input = temp;
    }

    if (input.is_relative()) {
      input = appdata / input;
    }

    auto dir = input;
    dir.remove_filename();

    // Ensure the directories exists
    if (!fs::exists(dir)) {
      file_handler::make_private_directory(dir);
    }
  }

  void path_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::string &input) {
    fs::path temp = input;

    path_f(vars, name, temp);

    input = temp.string();
  }

  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input) {
    auto it = vars.find(name);

    if (it == std::end(vars)) {
      return;
    }

    ::std::string_view val = it->second;

    // If value is something like: "756" instead of 756
    if (val.size() >= 2 && val[0] == '"') {
      val = val.substr(1, val.size() - 2);
    }

    // If that integer is in hexadecimal
    if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
      input = util::from_hex<int>(val.substr(2));
    } else if (const auto value = util::checked_from_chars(val.data(), val.data() + val.size())) {
      input = *value;
    }
    // Otherwise a decimal with no 64-bit value keeps the setting it had, as a missing key does.

    vars.erase(it);
  }

  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, ::std::optional<int> &input) {
    auto it = vars.find(name);

    if (it == std::end(vars)) {
      return;
    }

    ::std::string_view val = it->second;

    // If value is something like: "756" instead of 756
    if (val.size() >= 2 && val[0] == '"') {
      val = val.substr(1, val.size() - 2);
    }

    // If that integer is in hexadecimal
    if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
      input = util::from_hex<int>(val.substr(2));
    } else if (const auto value = util::checked_from_chars(val.data(), val.data() + val.size())) {
      input = *value;
    }
    // Otherwise a decimal with no 64-bit value keeps the setting it had, as a missing key does.

    vars.erase(it);
  }

  template<class F>
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  template<class F>
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, ::std::optional<int> &input, F &&f) {
    std::string tmp;
    string_f(vars, name, tmp);
    if (!tmp.empty()) {
      input = f(tmp);
    }
  }

  void int_between_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input, const std::pair<int, int> &range) {
    int temp = input;

    int_f(vars, name, temp);

    TUPLE_2D_REF(lower, upper, range);
    if (temp >= lower && temp <= upper) {
      input = temp;
    }
  }

  std::string capture_setting(std::unordered_map<std::string, std::string> &vars, std::string current) {
    string_f(vars, "capture", current);
    if (current == "auto"sv) {
      current.clear();
    }
    return current;
  }

  std::optional<bool> parse_bool(std::string_view value) {
    std::string normalized {value};
    std::transform(std::begin(normalized), std::end(normalized), std::begin(normalized), [](unsigned char ch) {
      return static_cast<char>(std::tolower(ch));
    });

    if (normalized == "true"sv ||
        normalized == "yes"sv ||
        normalized == "enable"sv ||
        normalized == "enabled"sv ||
        normalized == "on"sv ||
        normalized == "1"sv) {
      return true;
    }

    if (normalized == "false"sv ||
        normalized == "no"sv ||
        normalized == "disable"sv ||
        normalized == "disabled"sv ||
        normalized == "off"sv ||
        normalized == "0"sv) {
      return false;
    }

    return std::nullopt;
  }

  bool source_pacing_setting(std::unordered_map<std::string, std::string> &vars) {
    const auto option = vars.find("vrr_source_pacing");
    if (option == vars.end()) return false;
    const auto enabled = parse_bool(option->second).value_or(false);
    vars.erase(option);
    return enabled;
  }

  bool to_bool(std::string &boolean) {
    if (const auto parsed = parse_bool(boolean)) {
      return *parsed;
    }

    // What unrecognized values have always meant: a stray '1' anywhere in the
    // text reads as true. Kept so that no existing config file changes meaning,
    // and reported by bool_f rather than left silent.
    return std::find(std::begin(boolean), std::end(boolean), '1') != std::end(boolean);
  }

  void bool_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, bool &input) {
    std::string tmp;
    string_f(vars, name, tmp);

    if (tmp.empty()) {
      return;
    }

    if (!parse_bool(tmp)) {
      BOOST_LOG(warning) << "config: "sv << name << " expects a boolean, got: "sv << tmp
                         << " (use enabled or disabled)"sv;
    }

    input = to_bool(tmp);
  }

  void double_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, double &input) {
    std::string tmp;
    string_f(vars, name, tmp);

    if (tmp.empty()) {
      return;
    }

    if (const auto value = util::parse_decimal<double>(tmp)) {
      input = *value;
    }
  }

  void double_between_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, double &input, const std::pair<double, double> &range) {
    double temp = input;

    double_f(vars, name, temp);

    TUPLE_2D_REF(lower, upper, range);
    if (temp >= lower && temp <= upper) {
      input = temp;
    }
  }

  void list_string_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<std::string> &input) {
    std::string string;
    string_f(vars, name, string);

    if (string.empty()) {
      return;
    }

    input.clear();

    auto begin = std::cbegin(string);
    if (*begin == '[') {
      ++begin;
    }

    begin = std::find_if_not(begin, std::cend(string), whitespace);
    if (begin == std::cend(string)) {
      return;
    }

    auto pos = begin;
    while (pos < std::cend(string)) {
      if (*pos == '[') {
        pos = skip_list(pos + 1, std::cend(string)) + 1;
      } else if (*pos == ']') {
        break;
      } else if (*pos == ',') {
        input.emplace_back(begin, pos);
        pos = begin = std::find_if_not(pos + 1, std::cend(string), whitespace);
      } else {
        ++pos;
      }
    }

    if (pos != begin) {
      input.emplace_back(begin, pos);
    }
  }

  void list_prep_cmd_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<prep_cmd_t> &input) {
    std::string string;
    string_f(vars, name, string);

    std::stringstream jsonStream;

    // check if string is empty, i.e. when the value doesn't exist in the config file
    if (string.empty()) {
      return;
    }

    // We need to add a wrapping object to make it valid JSON, otherwise ptree cannot parse it.
    jsonStream << "{\"prep_cmd\":" << string << "}";

    boost::property_tree::ptree jsonTree;
    boost::property_tree::read_json(jsonStream, jsonTree);

    for (auto &[_, prep_cmd] : jsonTree.get_child("prep_cmd"s)) {
      auto do_cmd = prep_cmd.get_optional<std::string>("do"s);
      auto undo_cmd = prep_cmd.get_optional<std::string>("undo"s);
      auto elevated = prep_cmd.get_optional<bool>("elevated"s);

      input.emplace_back(do_cmd.value_or(""), undo_cmd.value_or(""), elevated.value_or(false));
    }
  }

  void list_server_cmd_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<server_cmd_t> &input) {
    std::string string;
    string_f(vars, name, string);

    std::stringstream jsonStream;

    // check if string is empty, i.e. when the value doesn't exist in the config file
    if (string.empty()) {
      return;
    }

    // We need to add a wrapping object to make it valid JSON, otherwise ptree cannot parse it.
    jsonStream << "{\"server_cmd\":" << string << "}";

    boost::property_tree::ptree jsonTree;
    boost::property_tree::read_json(jsonStream, jsonTree);

    for (auto &[_, prep_cmd] : jsonTree.get_child("server_cmd"s)) {
      auto cmd_name = prep_cmd.get_optional<std::string>("name"s);
      auto cmd_val = prep_cmd.get_optional<std::string>("cmd"s);
      auto elevated = prep_cmd.get_optional<bool>("elevated"s);

      input.emplace_back(cmd_name.value_or(""), cmd_val.value_or(""), elevated.value_or(false));
    }
  }

  void list_int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::vector<int> &input) {
    std::vector<std::string> list;
    list_string_f(vars, name, list);

    // check if list is empty, i.e. when the value doesn't exist in the config file
    if (list.empty()) {
      return;
    }

    // The framerate list must be cleared before adding values from the file configuration.
    // If the list is not cleared, then the specified parameters do not affect the behavior of the sunshine server.
    // That is, if you set only 30 fps in the configuration file, it will not work because by default, during initialization the list includes 10, 30, 60, 90 and 120 fps.
    auto previous = input;
    input.clear();
    for (auto &el : list) {
      ::std::string_view val = el;

      // If value is something like: "756" instead of 756
      if (val.size() >= 2 && val[0] == '"') {
        val = val.substr(1, val.size() - 2);
      }

      int tmp;

      // If the integer is a hexadecimal
      if (val.size() >= 2 && val.substr(0, 2) == "0x"sv) {
        tmp = util::from_hex<int>(val.substr(2));
      } else if (const auto value = util::checked_from_chars(val.data(), val.data() + val.size())) {
        tmp = *value;
      } else {
        // Refuse the whole list: dropping one element would re-pair every later keybindings entry.
        BOOST_LOG(warning) << "config: expected "sv << name << " to contain only integers --> keeping its previous value"sv;
        input = std::move(previous);
        return;
      }
      input.emplace_back(tmp);
    }
  }

  void map_int_int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::unordered_map<int, int> &input) {
    std::vector<int> list;
    list_int_f(vars, name, list);

    // The list needs to be a multiple of 2
    if (list.size() % 2) {
      BOOST_LOG(warning) << "config: expected "sv << name << " to have a multiple of two elements --> not "sv << list.size();
      return;
    }

    int x = 0;
    while (x < list.size()) {
      auto key = list[x++];
      auto val = list[x++];

      input.emplace(key, val);
    }
  }

  int apply_flags(const char *line) {
    int ret = 0;
    while (*line != '\0') {
      switch (*line) {
        case '0':
          config::sunshine.flags[config::flag::PIN_STDIN].flip();
          break;
        case '1':
          config::sunshine.flags[config::flag::FRESH_STATE].flip();
          break;
        case '2':
          config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE].flip();
          break;
        case 'p':
          config::sunshine.flags[config::flag::UPNP].flip();
          break;
        default:
          BOOST_LOG(warning) << "config: Unrecognized flag: ["sv << *line << ']' << std::endl;
          ret = -1;
      }

      ++line;
    }

    return ret;
  }

  std::vector<::std::string_view> &get_supported_gamepad_options() {
    const auto options = platf::supported_gamepads(nullptr);
    static std::vector<::std::string_view> opts {};
    opts.reserve(options.size());
    for (auto &opt : options) {
      opts.emplace_back(opt.name);
    }
    return opts;
  }

  int write_config_with_vaapi_settings(const std::string &path, const std::string &contents,
                                     const std::optional<std::string> &expected) {
    if (configuration_store::replace(path, contents, expected) != configuration_store::result::committed) return -1;
    vaapi::publish(parse_vaapi_settings(parse_config(contents)));
    return 0;
  }

  vaapi::settings_t parse_vaapi_settings(const std::unordered_map<std::string, std::string> &vars,
                                       vaapi::settings_t initial) {
    const auto text = [&](const char *key) -> std::string_view {
      const auto found = vars.find(key);
      return found == vars.end() ? std::string_view {} : found->second;
    };
    const auto option = [&](const char *key, auto &setting, const auto &names) {
      const auto value = text(key);
      if (value.empty()) return;
      if (const auto parsed = vaapi::parse(value, names)) setting = *parsed;
      else BOOST_LOG(warning) << "Ignoring invalid " << key << ": " << value;
    };
    option("vaapi_quality", initial.quality, vaapi::quality_names);
    option("vaapi_rc", initial.rc, vaapi::rc_names);
    const auto block = text("vaapi_blbrc");
    if (block == "auto") initial.blbrc.reset();
    else if (!block.empty()) {
      if (const auto parsed = parse_bool(block)) initial.blbrc = *parsed;
      else BOOST_LOG(warning) << "Ignoring invalid vaapi_blbrc: " << block;
    }
    const auto strict = text("vaapi_strict_rc_buffer");
    if (!strict.empty()) {
      if (const auto parsed = parse_bool(strict)) initial.strict_rc_buffer = *parsed;
      else BOOST_LOG(warning) << "Ignoring invalid vaapi_strict_rc_buffer: " << strict;
    }
    return initial;
  }

  std::string steamgriddb_api_key() {
    std::lock_guard<std::mutex> lock(steamgriddb_api_key_mutex);
    return sunshine.steamgriddb_api_key;
  }

  void set_steamgriddb_api_key(std::string key) {
    std::lock_guard<std::mutex> lock(steamgriddb_api_key_mutex);
    sunshine.steamgriddb_api_key = std::move(key);
  }

  std::vector<std::string> trusted_subnets() {
    std::lock_guard<std::mutex> lock(trusted_network_mutex);
    return nvhttp.trusted_subnets;
  }

  bool trusted_subnet_auto_pairing() {
    std::lock_guard<std::mutex> lock(trusted_network_mutex);
    return nvhttp.trusted_subnet_auto_pairing;
  }

  void set_trusted_network(std::vector<std::string> subnets, bool auto_pairing) {
    std::lock_guard<std::mutex> lock(trusted_network_mutex);
    nvhttp.trusted_subnets = std::move(subnets);
    nvhttp.trusted_subnet_auto_pairing = auto_pairing;
  }

  void apply_trusted_network(std::unordered_map<std::string, std::string> vars) {
    std::vector<std::string> subnets;
    bool auto_pairing = false;
    list_string_f(vars, "trusted_subnets", subnets);
    bool_f(vars, "trusted_subnet_auto_pairing", auto_pairing);
    set_trusted_network(std::move(subnets), auto_pairing);
  }

  video_t::ai_optimizer_t ai_optimizer_settings(std::unordered_map<std::string, std::string> &vars) {
    auto settings = ai_optimizer_defaults;
    bool_f(vars, "ai_enabled", settings.enabled);
    string_f(vars, "ai_provider", settings.provider);
    string_f(vars, "ai_model", settings.model);
    string_f(vars, "ai_auth_mode", settings.auth_mode);
    string_f(vars, "ai_api_key", settings.api_key);
    string_f(vars, "ai_base_url", settings.base_url);
    bool_f(vars, "ai_use_subscription", settings.use_subscription);
    string_f(vars, "ai_codex_home", settings.codex_home);
    int_f(vars, "ai_timeout_ms", settings.timeout_ms);
    int_f(vars, "ai_cache_ttl_hours", settings.cache_ttl_hours);
    return settings;
  }

  bool restrict_config_file_mode(const std::filesystem::path &path) {
#ifdef _WIN32
    (void) path;
    return true;
#else
    int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
  #ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
  #endif
    const int descriptor = ::open(path.c_str(), flags);
    if (descriptor < 0) {
      // A missing file has nothing to restrict, and a symlink is not followed.
      if (errno == ENOENT || errno == ELOOP) {
        return true;
      }
      BOOST_LOG(warning) << "Could not check the mode of ["sv << path.string() << "]: "sv << std::strerror(errno);
      return false;
    }
    struct stat metadata {};
    bool restricted = false;
    bool failed = false;
    if (::fstat(descriptor, &metadata) != 0) {
      failed = true;
    } else if (S_ISREG(metadata.st_mode) && metadata.st_uid == ::geteuid() &&
               (metadata.st_mode & 07777 & ~0600) != 0) {
      // The file can hold write-only API secrets. Keep stricter owner access,
      // and remove public read access as well as public write access.
      failed = ::fchmod(descriptor, metadata.st_mode & 0600) != 0;
      restricted = !failed;
    }
    const auto error = errno;
    ::close(descriptor);
    if (failed) {
      BOOST_LOG(warning) << "Could not restrict access to ["sv << path.string()
                         << "]: "sv << std::strerror(error) << ". The file may contain secrets and still has excess access."sv;
      return false;
    }
    if (restricted) {
      BOOST_LOG(info) << "Restricted access to ["sv << path.string() << "] (it was mode 0"sv
                      << std::oct << (metadata.st_mode & 07777) << std::dec
                      << "), keeping stored secrets private"sv;
    }
    return true;
#endif
  }

  std::string new_install_config(bool private_stream_available) {
    return private_stream_available ? "linux_stream_mode = headless_stream\n" : std::string {};
  }

  live_tuning_default_migration_e migrate_live_tuning_default(const std::string &config_file, const fs::path &record) {
    const std::string migration = "live_tuning_on_by_default";
    auto state = nlohmann::json::object();
    const auto previous = private_state_file::read_secure(record, 64 * 1024);
    if (previous.status != private_state_file::read_status_e::missing) {
      if (!previous) {
        return live_tuning_default_migration_e::failed;
      }
      state = nlohmann::json::parse(previous.payload, nullptr, false);
      if (!state.is_object() || (state.contains("applied") && !state["applied"].is_array())) {
        return live_tuning_default_migration_e::failed;
      }
    }
    auto applied = state.value("applied", nlohmann::json::array());
    if (std::any_of(applied.begin(), applied.end(), [&](const nlohmann::json &entry) {
          return entry.is_string() && entry.get<std::string>() == migration;
        })) {
      return live_tuning_default_migration_e::already_applied;
    }

    const auto snapshot = configuration_store::read(config_file);
    if (!snapshot) {
      return live_tuning_default_migration_e::failed;
    }
    // Read the value the way bool_f does at startup, so a file this turns on is one that runs with it off.
    const auto vars = parse_config(snapshot->contents);
    const auto option = vars.find("adaptive_bitrate_enabled");
    auto saved = option == vars.end() ? std::string {} : option->second;
    const bool turn_on = !saved.empty() && !to_bool(saved);
    if (turn_on && configuration_store::patch(config_file, {{"adaptive_bitrate_enabled", "enabled"}}, snapshot->revision) !=
                     configuration_store::result::committed) {
      return live_tuning_default_migration_e::failed;
    }

    // Without this record the next start would see a host turned off since as the old default.
    applied.push_back(migration);
    state["applied"] = std::move(applied);
    if (!private_state_file::write_atomic(record, state.dump())) {
      return live_tuning_default_migration_e::failed;
    }
    return turn_on ? live_tuning_default_migration_e::turned_on : live_tuning_default_migration_e::left_as_is;
  }

  std::optional<std::unordered_map<std::string, std::string>> loaded_config_file_vars() {
    std::lock_guard<std::mutex> lock(loaded_config_file_mutex);
    return loaded_config_file;
  }

  void apply_config(std::unordered_map<std::string, std::string> &&vars) {
#ifndef __ANDROID__
    // TODO: Android can possibly support this
    if (!fs::exists(stream.file_apps.c_str())) {
      file_handler::seed_user_file(POLARIS_ASSETS_DIR "/apps.json", stream.file_apps);
    }
#endif

    for (auto it = vars.begin(); it != vars.end();) {
      if (confighttp::validation::is_response_only_config_key(it->first)) {
        it = vars.erase(it);
      } else {
        ++it;
      }
    }

    for (auto &[name, val] : vars) {
      const auto log_val = redact_config_value(name, val);
    #ifdef _WIN32
      BOOST_LOG(info) << "config: ["sv << name << "] -- ["sv << utf8ToAcp(log_val) << ']';
    #else
      BOOST_LOG(info) << "config: ["sv << name << "] -- ["sv << log_val << ']';
    #endif
      modified_config_settings[name] = val;
    }

    bool_f(vars, "limit_framerate", video.limit_framerate);
    video.vrr_source_pacing = source_pacing_setting(vars);
    bool_f(vars, "double_refreshrate", video.double_refreshrate);
    int_f(vars, "qp", video.qp);
    int_between_f(vars, "hevc_mode", video.hevc_mode, {0, 3});
    int_between_f(vars, "av1_mode", video.av1_mode, {0, 3});
    int_between_f(vars, "hdr_mode", video.hdr_mode, {0, 2});
    int_between_f(vars, "nvenc_tune", video.nvenc_tune, {1, 3});
    int_f(vars, "min_threads", video.min_threads);
    string_f(vars, "sw_preset", video.sw.sw_preset);
    if (!video.sw.sw_preset.empty()) {
      video.sw.svtav1_preset = sw::svtav1_preset_from_view(video.sw.sw_preset);
    }
    string_f(vars, "sw_tune", video.sw.sw_tune);

    int_between_f(vars, "nvenc_preset", video.nv.quality_preset, {1, 7});
    int_between_f(vars, "nvenc_vbv_increase", video.nv.vbv_percentage_increase, {0, 400});
    bool_f(vars, "nvenc_spatial_aq", video.nv.adaptive_quantization);
    generic_f(vars, "nvenc_twopass", video.nv.two_pass, nv::twopass_from_view);
    generic_f(vars, "nvenc_split_encode_mode", video.nv.split_encode_mode, nv::split_encode_mode_from_view);
    bool_f(vars, "nvenc_h264_cavlc", video.nv.h264_cavlc);
    bool_f(vars, "nvenc_intra_refresh", video.nv.intra_refresh);
    bool_f(vars, "nvenc_realtime_hags", video.nv_realtime_hags);
    bool_f(vars, "nvenc_opengl_vulkan_on_dxgi", video.nv_opengl_vulkan_on_dxgi);
    bool_f(vars, "nvenc_latency_over_power", video.nv_sunshine_high_power_mode);

#if !defined(__ANDROID__) && !defined(__APPLE__)
    video.nv_legacy.preset = video.nv.quality_preset + 11;
    video.nv_legacy.multipass = video.nv.two_pass == nvenc::nvenc_two_pass::quarter_resolution ? NV_ENC_TWO_PASS_QUARTER_RESOLUTION :
                                video.nv.two_pass == nvenc::nvenc_two_pass::full_resolution    ? NV_ENC_TWO_PASS_FULL_RESOLUTION :
                                                                                                 NV_ENC_MULTI_PASS_DISABLED;
    video.nv_legacy.h264_coder = video.nv.h264_cavlc ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
    video.nv_legacy.aq = video.nv.adaptive_quantization;
    video.nv_legacy.vbv_percentage_increase = video.nv.vbv_percentage_increase;
#endif

    int_f(vars, "qsv_preset", video.qsv.qsv_preset, qsv::preset_from_view);
    int_f(vars, "qsv_coder", video.qsv.qsv_cavlc, qsv::coder_from_view);
    bool_f(vars, "qsv_slow_hevc", video.qsv.qsv_slow_hevc);

    std::string quality;
    string_f(vars, "amd_quality", quality);
    if (!quality.empty()) {
      video.amd.amd_quality_h264 = amd::quality_from_view<amd::quality_h264_e>(quality, video.amd.amd_quality_h264);
      video.amd.amd_quality_hevc = amd::quality_from_view<amd::quality_hevc_e>(quality, video.amd.amd_quality_hevc);
      video.amd.amd_quality_av1 = amd::quality_from_view<amd::quality_av1_e>(quality, video.amd.amd_quality_av1);
    }

    std::string rc;
    string_f(vars, "amd_rc", rc);
    int_f(vars, "amd_coder", video.amd.amd_coder, amd::coder_from_view);
    if (!rc.empty()) {
      video.amd.amd_rc_h264 = amd::rc_from_view<amd::rc_h264_e>(rc, video.amd.amd_rc_h264);
      video.amd.amd_rc_hevc = amd::rc_from_view<amd::rc_hevc_e>(rc, video.amd.amd_rc_hevc);
      video.amd.amd_rc_av1 = amd::rc_from_view<amd::rc_av1_e>(rc, video.amd.amd_rc_av1);
    }

    std::string usage;
    string_f(vars, "amd_usage", usage);
    if (!usage.empty()) {
      video.amd.amd_usage_h264 = amd::usage_from_view<amd::usage_h264_e>(usage, video.amd.amd_usage_h264);
      video.amd.amd_usage_hevc = amd::usage_from_view<amd::usage_hevc_e>(usage, video.amd.amd_usage_hevc);
      video.amd.amd_usage_av1 = amd::usage_from_view<amd::usage_av1_e>(usage, video.amd.amd_usage_av1);
    }

    bool_f(vars, "amd_preanalysis", (bool &) video.amd.amd_preanalysis);
    bool_f(vars, "amd_vbaq", (bool &) video.amd.amd_vbaq);
    bool_f(vars, "amd_enforce_hrd", (bool &) video.amd.amd_enforce_hrd);

    int_f(vars, "vt_coder", video.vt.vt_coder, vt::coder_from_view);
    int_f(vars, "vt_software", video.vt.vt_allow_sw, vt::allow_software_from_view);
    int_f(vars, "vt_software", video.vt.vt_require_sw, vt::force_software_from_view);
    int_f(vars, "vt_realtime", video.vt.vt_realtime, vt::rt_from_view);

    video.vaapi = parse_vaapi_settings(vars, video.vaapi);
    vaapi::publish(video.vaapi);
    for (const auto key : {"vaapi_quality", "vaapi_rc", "vaapi_blbrc", "vaapi_strict_rc_buffer"}) vars.erase(key);

    int_f(vars, "vk_tune", video.vk.tune);
    int_f(vars, "vk_rc_mode", video.vk.rc_mode);
    int_between_f(vars, "vk_quality", video.vk.quality, {0, INT_MAX});

    video.capture = capture_setting(vars, std::move(video.capture));
    string_f(vars, "encoder", video.encoder);
    string_f(vars, "adapter_name", video.adapter_name);
    string_f(vars, "output_name", video.output_name);

    generic_f(vars, "dd_configuration_option", video.dd.configuration_option, dd::config_option_from_view);
    generic_f(vars, "dd_resolution_option", video.dd.resolution_option, dd::resolution_option_from_view);
    string_f(vars, "dd_manual_resolution", video.dd.manual_resolution);
    generic_f(vars, "dd_refresh_rate_option", video.dd.refresh_rate_option, dd::refresh_rate_option_from_view);
    string_f(vars, "dd_manual_refresh_rate", video.dd.manual_refresh_rate);
    generic_f(vars, "dd_hdr_option", video.dd.hdr_option, dd::hdr_option_from_view);
    {
      int value = -1;
      int_between_f(vars, "dd_config_revert_delay", value, {0, std::numeric_limits<int>::max()});
      if (value >= 0) {
        video.dd.config_revert_delay = std::chrono::milliseconds {value};
      }
    }
    bool_f(vars, "dd_config_revert_on_disconnect", video.dd.config_revert_on_disconnect);
    generic_f(vars, "dd_mode_remapping", video.dd.mode_remapping, dd::mode_remapping_from_view);
    {
      int value = 0;
      int_between_f(vars, "dd_wa_hdr_toggle_delay", value, {0, 3000});
      video.dd.wa.hdr_toggle_delay = std::chrono::milliseconds {value};
    }

    bool_f(vars, "adaptive_bitrate_enabled", video.adaptive_bitrate.enabled);
    bool_f(vars, "adaptive_bitrate_native_downward", video.adaptive_bitrate.native_downward);
    int_between_f(vars, "adaptive_bitrate_min", video.adaptive_bitrate.min_bitrate_kbps, {500, 1000000});
    // Still read so existing files load. A session lifts this ceiling to the
    // client's own request, so it no longer limits any stream's bitrate. A host
    // that set it as a cap is told so, since the settings page no longer shows it.
    if (const auto advice = retired_adaptive_bitrate_max_warning(vars); !advice.empty()) {
      BOOST_LOG(warning) << advice;
    }
    int_between_f(vars, "adaptive_bitrate_max", video.adaptive_bitrate.max_bitrate_kbps, {1000, 1000000});

    int_f(vars, "max_bitrate", video.max_bitrate);
    double_between_f(vars, "minimum_fps_target", video.minimum_fps_target, {0.0, 1000.0});
    int_between_f(vars, "color_range", video.color_range, {0, 2});

    string_f(vars, "linux_streaming_output", video.linux_display.streaming_output);
    video.linux_display.saved_streaming_output = video.linux_display.streaming_output;
    string_f(vars, "linux_primary_output", video.linux_display.primary_output);
    bool_f(vars, "linux_auto_manage_displays", video.linux_display.auto_manage_displays);
    bool_f(vars, "linux_use_cage_compositor", video.linux_display.use_cage_compositor);
    bool_f(vars, "headless_mode", video.linux_display.headless_mode);
    bool_f(vars, "linux_prefer_gpu_native_capture", video.linux_display.prefer_gpu_native_capture);
    bool_f(vars, "linux_capture_profile", video.linux_display.capture_profile);
    int_between_f(vars, "headless_max_refresh_rate", video.linux_display.headless_max_refresh_rate, {0, 1000});
    string_f(vars, "linux_stream_mode", video.linux_display.stream_mode);
    string_f(vars, "linux_private_runtime", video.linux_display.private_runtime);
    string_f(vars, "headless_swap_mode", video.linux_display.headless_swap_mode);
    // Legacy boolean → headless_swap_mode when the new key is absent.
    {
      const bool has_swap_mode = vars.count("headless_swap_mode") > 0;
      bool legacy_swap_primary = false;
      const bool has_legacy = vars.count("headless_swap_primary") > 0;
      bool_f(vars, "headless_swap_primary", legacy_swap_primary);
      if (has_legacy && !has_swap_mode) {
        video.linux_display.headless_swap_mode = legacy_swap_primary ? "privacy" : "off";
      }
    }
    string_restricted_f(
      vars,
      "linux_virtual_display_backend",
      video.linux_display.virtual_display_backend,
      {"auto"sv, "evdi"sv, "kwin"sv, "wlr"sv, "kscreen"sv}
    );

    string_f(vars, "fallback_mode", video.fallback_mode);
    string_f(vars, "display_plan", video.display_plan);
    bool_f(vars, "isolated_virtual_display_option", video.isolated_virtual_display_option);
    bool_f(vars, "ignore_encoder_probe_failure", video.ignore_encoder_probe_failure);
    bool_f(vars, "webrtc_browser_streaming", video.browser_streaming);
    bool_f(vars, "browser_streaming", video.browser_streaming);

    // AI Optimizer
    video.ai_optimizer = ai_optimizer_settings(vars);

    path_f(vars, "pkey", nvhttp.pkey);
    path_f(vars, "cert", nvhttp.cert);
    string_f(vars, "sunshine_name", nvhttp.sunshine_name);
    path_f(vars, "log_path", config::sunshine.log_file);
    path_f(vars, "file_state", nvhttp.file_state);

    // Must be run after "file_state"
    config::sunshine.credentials_file = config::nvhttp.file_state;
    path_f(vars, "credentials_file", config::sunshine.credentials_file);

    string_f(vars, "external_ip", nvhttp.external_ip);
    list_string_f(vars, "trusted_subnets", nvhttp.trusted_subnets);
    bool_f(vars, "trusted_subnet_auto_pairing", nvhttp.trusted_subnet_auto_pairing);
    list_prep_cmd_f(vars, "global_prep_cmd", config::sunshine.prep_cmds);
    list_prep_cmd_f(vars, "global_state_cmd", config::sunshine.state_cmds);
    list_server_cmd_f(vars, "server_cmd", config::sunshine.server_cmds);
    string_f(vars, "api_key", config::sunshine.api_key);
    string_f(vars, "steamgriddb_api_key", config::sunshine.steamgriddb_api_key);

    string_f(vars, "audio_sink", audio.sink);
    string_f(vars, "virtual_sink", audio.virtual_sink);
    bool_f(vars, "stream_audio", audio.stream);
    bool_f(vars, "install_steam_audio_drivers", audio.install_steam_drivers);
    bool_f(vars, "keep_sink_default", audio.keep_default);
    bool_f(vars, "auto_capture_sink", audio.auto_capture);

    string_restricted_f(vars, "origin_web_ui_allowed", nvhttp.origin_web_ui_allowed, {"pc"sv, "lan"sv, "wan"sv});

    int to = -1;
    int_between_f(vars, "ping_timeout", to, {-1, std::numeric_limits<int>::max()});
    if (to != -1) {
      stream.ping_timeout = std::chrono::milliseconds(to);
    }

    int disconnect_resume_timeout_seconds = -1;
    int_between_f(vars, "disconnect_resume_timeout_seconds", disconnect_resume_timeout_seconds, {-1, 24 * 60 * 60});
    if (disconnect_resume_timeout_seconds != -1) {
      stream.disconnect_resume_timeout = std::chrono::seconds(disconnect_resume_timeout_seconds);
    }

    int_between_f(vars, "lan_encryption_mode", stream.lan_encryption_mode, {0, 2});
    int_between_f(vars, "wan_encryption_mode", stream.wan_encryption_mode, {0, 2});

    path_f(vars, "file_apps", stream.file_apps);
    int_between_f(vars, "fec_percentage", stream.fec_percentage, {1, 255});

    int_between_f(vars, "max_sessions", stream.max_sessions, {0, 8});

    bool_f(vars, "wire_pacing", stream.wire_pacing);
    int_between_f(vars, "wire_pacing_headroom", stream.wire_pacing_headroom, {100, 1000});

    map_int_int_f(vars, "keybindings"s, input.keybindings);

    // This config option will only be used by the UI
    // When editing in the config file itself, use "keybindings"
    bool map_rightalt_to_win = false;
    bool_f(vars, "key_rightalt_to_key_win", map_rightalt_to_win);

    if (map_rightalt_to_win) {
      input.keybindings.emplace(0xA5, 0x5B);
    }

    to = std::numeric_limits<int>::min();
    int_f(vars, "back_button_timeout", to);

    if (to > std::numeric_limits<int>::min()) {
      input.back_button_timeout = std::chrono::milliseconds {to};
      if (const auto advice = back_button_timeout_warning(to); !advice.empty()) {
        BOOST_LOG(warning) << advice;
      }
    }

    double repeat_frequency {0};
    double_between_f(vars, "key_repeat_frequency", repeat_frequency, {0, std::numeric_limits<double>::max()});

    if (repeat_frequency > 0) {
      config::input.key_repeat_period = std::chrono::duration<double> {1 / repeat_frequency};
    }

    to = -1;
    int_f(vars, "key_repeat_delay", to);
    if (to >= 0) {
      input.key_repeat_delay = std::chrono::milliseconds {to};
    }

    string_restricted_f(vars, "gamepad"s, input.gamepad, get_supported_gamepad_options());
    bool_f(vars, "ds4_back_as_touchpad_click", input.ds4_back_as_touchpad_click);
    bool_f(vars, "motion_as_ds4", input.motion_as_ds4);
    bool_f(vars, "touchpad_as_ds4", input.touchpad_as_ds4);
    bool_f(vars, "ds5_inputtino_randomize_mac", input.ds5_inputtino_randomize_mac);
    bool_f(vars, "headless_gamepad_isolation", input.headless_gamepad_isolation);
    bool_f(vars, "client_gamepad_seat_isolation", input.client_gamepad_seat_isolation);
    bool_f(vars, "client_keyboard_mouse_seat_isolation", input.client_keyboard_mouse_seat_isolation);
    bool_f(vars, "multiseat_moonlight_input", input.multiseat_moonlight_input);
    bool_f(vars, "multiseat_enabled", multiseat.enabled);
    string_f(vars, "multiseat_config", multiseat.config_file);

    bool_f(vars, "mouse", input.mouse);
    bool_f(vars, "mouse_cursor_visible", input.mouse_cursor_visible);
    bool_f(vars, "keyboard", input.keyboard);
    bool_f(vars, "controller", input.controller);

    bool_f(vars, "always_send_scancodes", input.always_send_scancodes);

    bool_f(vars, "high_resolution_scrolling", input.high_resolution_scrolling);
    bool_f(vars, "native_pen_touch", input.native_pen_touch);
    bool_f(vars, "enable_input_only_mode", input.enable_input_only_mode);

    bool_f(vars, "system_tray", sunshine.system_tray);
    bool_f(vars, "beat_times_lookup", sunshine.beat_times_lookup);
    bool_f(vars, "hide_tray_controls", sunshine.hide_tray_controls);
    bool_f(vars, "enable_pairing", sunshine.enable_pairing);
    bool_f(vars, "enable_discovery", sunshine.enable_discovery);
    bool_f(vars, "envvar_compatibility_mode", sunshine.envvar_compatibility_mode);
    bool_f(vars, "notify_pre_releases", sunshine.notify_pre_releases);
    bool_f(vars, "legacy_ordering", sunshine.legacy_ordering);
    bool_f(vars, "benchmark_mode_enabled", sunshine.benchmark_mode_enabled);
    bool_f(vars, "host_sleep_enabled", sunshine.host_sleep_enabled);
    bool_f(vars, "keep_desktop_steam_running", sunshine.keep_desktop_steam_running);
    bool_f(vars, "forward_rumble", input.forward_rumble);

    int port = sunshine.port;
    int_between_f(vars, "port"s, port, {1024 + nvhttp::PORT_HTTPS, 65535 - rtsp_stream::RTSP_SETUP_PORT});
    sunshine.port = (std::uint16_t) port;

    string_restricted_f(vars, "address_family", sunshine.address_family, {"ipv4"sv, "both"sv});

    bool upnp = false;
    bool_f(vars, "upnp"s, upnp);

    if (upnp) {
      config::sunshine.flags[config::flag::UPNP].flip();
    }

    string_restricted_f(vars, "locale", config::sunshine.locale, {
                                                                   "bg"sv,  // Bulgarian
                                                                   "cs"sv,  // Czech
                                                                   "de"sv,  // German
                                                                   "en"sv,  // English
                                                                   "en_GB"sv,  // English (UK)
                                                                   "en_US"sv,  // English (US)
                                                                   "es"sv,  // Spanish
                                                                   "fr"sv,  // French
                                                                   "hu"sv,  // Hungarian
                                                                   "it"sv,  // Italian
                                                                   "ja"sv,  // Japanese
                                                                   "ko"sv,  // Korean
                                                                   "pl"sv,  // Polish
                                                                   "pt"sv,  // Portuguese
                                                                   "pt_BR"sv,  // Portuguese (Brazilian)
                                                                   "ru"sv,  // Russian
                                                                   "sv"sv,  // Swedish
                                                                   "tr"sv,  // Turkish
                                                                   "uk"sv,  // Ukrainian
                                                                   "vi"sv,  // Vietnamese
                                                                   "zh"sv,  // Chinese
                                                                   "zh_TW"sv,  // Chinese (Traditional)
                                                                 });

    std::string log_level_string;
    string_f(vars, "min_log_level", log_level_string);

    if (!log_level_string.empty()) {
      if (log_level_string == "verbose"sv) {
        sunshine.min_log_level = 0;
      } else if (log_level_string == "debug"sv) {
        sunshine.min_log_level = 1;
      } else if (log_level_string == "info"sv) {
        sunshine.min_log_level = 2;
      } else if (log_level_string == "warning"sv) {
        sunshine.min_log_level = 3;
      } else if (log_level_string == "error"sv) {
        sunshine.min_log_level = 4;
      } else if (log_level_string == "fatal"sv) {
        sunshine.min_log_level = 5;
      } else if (log_level_string == "none"sv) {
        sunshine.min_log_level = 6;
      } else {
        // accept digit directly
        auto val = log_level_string[0];
        if (val >= '0' && val < '7') {
          sunshine.min_log_level = val - '0';
        }
      }
    }

    auto it = vars.find("flags"s);
    if (it != std::end(vars)) {
      apply_flags(it->second.c_str());

      vars.erase(it);
    }

    // Recording / replay buffer options
    bool_f(vars, "recording_enabled", recording.enabled);
    bool_f(vars, "recording_replay_buffer", recording.replay_buffer);
    string_f(vars, "recording_output_dir", recording.output_dir);
    int_between_f(vars, "recording_replay_buffer_minutes", recording.replay_buffer_minutes, {1, 60});

#ifdef __linux__
    stream_display_policy::normalize_config_from_load();
#endif

    if (sunshine.min_log_level <= 3) {
      for (auto &[var, _] : vars) {
        std::cout << "Warning: Unrecognized configurable option ["sv << var << ']' << std::endl;
      }
    }

    ::video::active_hevc_mode = video.hevc_mode;
    ::video::active_av1_mode = video.av1_mode;
  }

  bool is_valid_command_prefix(std::string_view argument) {
    if (argument.empty()) {
      return true;
    }
    if (argument.front() == '-') {
      if (argument.size() >= 2 && argument[1] == '-') {
        return false;
      }
      return std::ranges::all_of(argument.substr(1), [](char flag) {
        return "012p"sv.find(flag) != std::string_view::npos;
      });
    }
    if (argument.find('=') == std::string_view::npos) {
      return true;
    }

    const auto [_, parsed] = parse_option(argument.begin(), argument.end());
    return parsed.has_value();
  }

  bool created_default_library = false;

  int parse(int argc, char *argv[]) {
    created_default_library = false;
    std::unordered_map<std::string, std::string> cmd_vars;
    bool config_file_from_cli = false;
#ifdef _WIN32
    bool shortcut_launch = false;
    bool service_admin_launch = false;
#endif

    for (auto x = 1; x < argc; ++x) {
      auto line = argv[x];

      if (line == "--help"sv) {
        logging::print_help(*argv);
        return 1;
      }
#ifdef _WIN32
      else if (line == "--shortcut"sv) {
        shortcut_launch = true;
      } else if (line == "--shortcut-admin"sv) {
        service_admin_launch = true;
      }
#endif
      else if (*line == '-') {
        if (*(line + 1) == '-') {
          sunshine.cmd.name = line + 2;
          sunshine.cmd.argc = argc - x - 1;
          sunshine.cmd.argv = argv + x + 1;

          break;
        }
        if (apply_flags(line + 1)) {
          logging::print_help(*argv);
          return -1;
        }
      } else {
        auto line_end = line + strlen(line);

        auto pos = std::find(line, line_end, '=');
        if (pos == line_end) {
          sunshine.config_file = line;
          config_file_from_cli = true;
        } else {
          TUPLE_EL(var, 1, parse_option(line, line_end));
          if (!var) {
            logging::print_help(*argv);
            return -1;
          }

          TUPLE_EL_REF(name, 0, *var);

          auto it = cmd_vars.find(name);
          if (it != std::end(cmd_vars)) {
            cmd_vars.erase(it);
          }

          cmd_vars.emplace(std::move(*var));
        }
      }
    }

    bool config_loaded = false;
    try {
      // Create every missing appdata component owner-only, including .config
      // under umask 002. Keep the existing repair of Polaris's own directory
      // below; existing ancestors retain their modes and the private-state
      // guard continues to refuse unsafe ones.
      const auto appdata_dir = platf::appdata();
      file_handler::make_private_directory(appdata_dir);
      if (std::error_code permissions_error; true) {
        fs::permissions(
          appdata_dir,
          fs::perms::owner_all,
          fs::perm_options::replace,
          permissions_error
        );
        if (permissions_error) {
          BOOST_LOG(warning)
            << "Could not restrict ["sv << appdata_dir.string()
            << "] to this account: "sv << permissions_error.message()
            << ". Saving credentials will fail if it is group or other writable."sv;
        }
      }

      // Migration: if an older Polaris build left a Sunshine-named config in
      // Polaris's own config directory, copy it to polaris.conf once. Keep the
      // active config path on polaris.conf so future saves are independent.
      if (!config_file_from_cli && !fs::exists(sunshine.config_file)) {
        const auto old_config = appdata_dir / "sunshine.conf";
        if (fs::exists(old_config)) {
          std::error_code size_error;
          const auto size = fs::file_size(old_config, size_error);
          if (size_error || size > 4 * 1024 * 1024) {
            BOOST_LOG(error) << "Could not read legacy config " << old_config << " for migration";
            return -1;
          }
          std::ifstream legacy_file {old_config, std::ios::binary};
          std::string contents(size, '\0');
          legacy_file.read(contents.data(), static_cast<std::streamsize>(contents.size()));
          if (!legacy_file || legacy_file.peek() != std::char_traits<char>::eof() ||
              configuration_store::initialize(sunshine.config_file, contents) != configuration_store::result::committed) {
            BOOST_LOG(error) << "Could not migrate legacy config " << old_config << " to " << sunshine.config_file;
            return -1;
          } else {
            BOOST_LOG(info) << "Migrated legacy config from " << old_config << " to " << sunshine.config_file;
          }
        }
      }

      bool new_empty_profile = false;
      // Create the config file if it does not exist, which only happens on a new
      // install: an existing host has a file, even an empty one.
      if (!fs::exists(sunshine.config_file)) {
        // Existing profiles, including imported Libraries and older opt-outs, stay player-owned.
        new_empty_profile = fs::is_empty(appdata_dir);
        auto cfg_file = std::ostringstream {};
      #ifdef _WIN32
        cfg_file << "server_cmd = [{\"name\":\"Bubbles\",\"cmd\":\"bubbles.scr\",\"elevated\":false}]\n";
      #endif
      #ifdef __linux__
        // Private Stream is the recommended mode, and the Fedora, Ubuntu and Arch
        // packages bring labwc and wlr-randr for it. SteamOS cannot install labwc,
        // so a host without them keeps the derived Mirror Desktop.
        const bool private_stream_available =
          !platf::linux_util::find_executable_in_path("labwc").empty() &&
          !platf::linux_util::find_executable_in_path("wlr-randr").empty();
        cfg_file << new_install_config(private_stream_available);
        BOOST_LOG(info) << (private_stream_available ?
                              "New install: streams start in Private Stream"sv :
                              "New install: labwc or wlr-randr is not on the PATH, so streams start in Mirror Desktop"sv);
      #endif
        if (configuration_store::initialize(sunshine.config_file, cfg_file.str()) != configuration_store::result::committed) {
          BOOST_LOG(error) << "Could not create configuration file " << sunshine.config_file;
          return -1;
        }
      }

      // Older versions created files through the umask. Restrict those files
      // before reading secrets or admitting settings saves.
      restrict_config_file_mode(sunshine.config_file);

      // Live Tuning is on by default from 1.5.0, and older saves wrote the old default into the file.
      // Turn it on there once, before the read below, so this start already streams with it.
      const auto migrations_record = fs::path(sunshine.config_file).parent_path() / "settings_migrations.json";
      switch (migrate_live_tuning_default(sunshine.config_file, migrations_record)) {
        case live_tuning_default_migration_e::turned_on:
          BOOST_LOG(info) << "Live Tuning is on by default from 1.5.0, so ["sv << sunshine.config_file
                          << "] now has it on. Turn it off in Quick Controls or Audio/Video settings and it stays off."sv;
          break;
        case live_tuning_default_migration_e::failed:
          BOOST_LOG(warning) << "Could not finish applying Live Tuning's 1.5.0 default to ["sv << sunshine.config_file
                             << "] and recording it in ["sv << migrations_record.string()
                             << "]; the next start tries again."sv;
          break;
        case live_tuning_default_migration_e::already_applied:
        case live_tuning_default_migration_e::left_as_is:
          break;
      }

      // Read config file
      auto vars = parse_config(file_handler::read_file(sunshine.config_file.c_str()));
      {
        // Settings saves judge a restart against this file, not against the file before each save.
        std::lock_guard<std::mutex> lock(loaded_config_file_mutex);
        loaded_config_file = vars;
      }

      for (auto &[name, value] : cmd_vars) {
        vars.insert_or_assign(std::move(name), std::move(value));
      }

      // Apply the config. Note: This will try to create any paths
      // referenced in the config, so we may receive exceptions if
      // the path is incorrect or inaccessible.
      apply_config(std::move(vars));
      created_default_library = new_empty_profile && fs::path(stream.file_apps) == appdata_dir / "apps.json" &&
                                fs::is_regular_file(fs::symlink_status(stream.file_apps));
      config_loaded = true;
    } catch (const std::filesystem::filesystem_error &err) {
      BOOST_LOG(fatal) << "Failed to apply config: "sv << err.what();
    } catch (const boost::filesystem::filesystem_error &err) {
      BOOST_LOG(fatal) << "Failed to apply config: "sv << err.what();
    }

#ifdef _WIN32
    // UCRT64 raises an access denied exception if launching from the shortcut
    // as non-admin and the config folder is not yet present; we can defer
    // so that service instance will do the work instead.

    if (!config_loaded && !shortcut_launch) {
      BOOST_LOG(fatal) << "To relaunch Apollo successfully, use the shortcut in the Start Menu. Do not run sunshine.exe manually."sv;
      std::this_thread::sleep_for(10s);
#else
    if (!config_loaded) {
#endif
      return -1;
    }

#ifdef _WIN32
    // We have to wait until the config is loaded to handle these launches,
    // because we need to have the correct base port loaded in our config.
    // Exception: UCRT64 shortcut_launch instances may have no config loaded due to
    // insufficient permissions to create folder; port defaults will be acceptable.
    if (service_admin_launch) {
      // This is a relaunch as admin to start the service
      service_ctrl::start_service();

      // Always return 1 to ensure Sunshine doesn't start normally
      return 1;
    }
    if (shortcut_launch) {
      if (!service_ctrl::is_service_running()) {
        // If the service isn't running, relaunch ourselves as admin to start it
        WCHAR executable[MAX_PATH];
        GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));

        SHELLEXECUTEINFOW shell_exec_info {};
        shell_exec_info.cbSize = sizeof(shell_exec_info);
        shell_exec_info.fMask = SEE_MASK_NOASYNC | SEE_MASK_NO_CONSOLE | SEE_MASK_NOCLOSEPROCESS;
        shell_exec_info.lpVerb = L"runas";
        shell_exec_info.lpFile = executable;
        shell_exec_info.lpParameters = L"--shortcut-admin";
        shell_exec_info.nShow = SW_NORMAL;
        if (!ShellExecuteExW(&shell_exec_info)) {
          auto winerr = GetLastError();
          BOOST_LOG(error) << "Failed executing shell command: " << winerr << std::endl;
          return 1;
        }

        // Wait for the elevated process to finish starting the service
        WaitForSingleObject(shell_exec_info.hProcess, INFINITE);
        CloseHandle(shell_exec_info.hProcess);

        // Wait for the UI to be ready for connections
        service_ctrl::wait_for_ui_ready();
      }

      // Launch the web UI
      launch_ui();

      // Always return 1 to ensure Sunshine doesn't start normally
      return 1;
    }
#endif

    return 0;
  }
}  // namespace config
