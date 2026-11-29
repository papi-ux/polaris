/**
 * @file src/video.cpp
 * @brief Definitions for video.
 */
// standard includes
#include <algorithm>
#include <atomic>
#include <bitset>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <list>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

// lib includes
#include <boost/pointer_cast.hpp>

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

// local includes
#ifdef POLARIS_BUILD_PYROWAVE
  #include "src/platform/linux/pyrowave_capture_frame.h"
  #include "src/platform/linux/pyrowave_encode.h"
#endif
#include "adaptive_bitrate.h"
#include "video_bitrate.h"
#include "process.h"
#include "cbs.h"
#include "config.h"
#include "display_device.h"
#include "globals.h"
#include "input.h"
#include "launch_failure.h"
#include "logging.h"
#include "nvenc/nvenc_base.h"
#include "platform/common.h"
#include "stream.h"
#include "stream_stats.h"
#include "sync.h"
#include "video.h"
#include "verified_action.h"
#include "video_frame_pacing.h"
#include "encoder_probe_reuse.h"
#include "vrr_clock_proof.h"
#include "vrr_epoch_authority.h"
#include "vrr_pacing_receipt.h"
#include "vrr_source_pacing.h"
#include "vrr_source_time.h"
#include "vrr_trace_clock.h"
#include <iomanip>

#ifdef __linux__
  #include <ffnvcodec/dynlink_cuda.h>
extern "C" {
  #include <libavutil/hwcontext_cuda.h>
}
  #include "nvenc/nvenc_cuda.h"
  #include "nvenc/nvenc_utils.h"
  #include "platform/linux/encoder_auto_policy.h"
  #include "platform/linux/stream_runtime.h"
  #include "platform/linux/vrr_clock_probe.h"
  #include "platform/linux/session_media.h"
  #include "platform/linux/cuda.h"
  #include "platform/linux/graphics.h"
  #include "platform/linux/misc.h"
  #include "platform/linux/encoder_probe_identity.h"
  #include "platform/linux/encoder_probe_driver_proof.h"
  #include "platform/linux/vaapi.h"
  #include "platform/linux/kms_connector_selection.h"
  #include "platform/linux/stream_display_policy.h"
  #ifdef POLARIS_BUILD_VULKAN
    #include "platform/linux/vulkan_encode.h"
  #endif
#endif

#ifdef _WIN32
  #include "platform/windows/virtual_display.h"
extern "C" {
  #include <libavutil/hwcontext_d3d11va.h>
}
#endif

using namespace std::literals;

namespace video {

  void record_queue_eviction(const packet_t &packet) {
    if (!packet) return;
    // The shared host queue may evict a different session's frame. Its existing
    // destination lease protects that session through the generation lookup and
    // stats write, and rejects stopped/expired owners. Browser capture has no
    // host-session destination and therefore contributes no per-client count.
    auto owner = packet->channel_data.acquire();
    if (!owner) return;
    stream_stats::record_video_queue_eviction(
      stream::session::generation(*static_cast<stream::session_t *>(owner.get())));
  }

  namespace {

    probe_reuse::cache_t successful_probe;
#ifdef __linux__
    // Access under encoder_state_mutex; only a full writer-owned probe collects
    // provider evidence. Live validation under a reader lease cannot mutate it.
    std::shared_ptr<platf::encoder_probe_identity::driver_proof_t> probe_drivers;
    thread_local std::shared_ptr<platf::encoder_probe_identity::driver_proof_t> collecting_probe_drivers;
#endif
#ifdef POLARIS_TESTS
    struct probe_test_hooks_t {
      probe_reuse::identity_t identity;
      std::function<bool(encoder_t &, bool)> validate;
      /// The kernel driver Auto plans for, in place of the selected render node's. Empty reads the
      /// real one.
      std::string gpu_driver;
    };
    thread_local const probe_test_hooks_t *probe_test_hooks = nullptr;
    thread_local const std::function<capture_preparation_e(const config_t &, std::shared_ptr<void> &)> *capture_prepare_test_hook = nullptr;
    /// Runs right after a frame's successful conversion in the parallel encode loop, standing in
    /// for a conversion that blocks while the world changes.
    thread_local const std::function<void()> *after_convert_test_hook = nullptr;
#endif

#ifdef __linux__
    /**
     * @brief Local labwc snapshot for encode/capture override sites (one façade read).
     */
    struct labwc_snapshot_t {
      bool running = false;
      platf::runtime_state_t state {};
    };

    labwc_snapshot_t snapshot_labwc() {
      labwc_snapshot_t snap;
      snap.running = stream_runtime::labwc::is_running();
      if (snap.running) {
        snap.state = stream_runtime::labwc::runtime_state();
      }
      return snap;
    }

    bool labwc_gpu_native_override_active() {
      if (!::config::video.linux_display.use_cage_compositor) {
        return false;
      }
      const auto labwc = snapshot_labwc();
      return labwc.running && labwc.state.gpu_native_override_active;
    }
#endif

    encoder_selection_info_t planned_encoder_selection_info() {
      encoder_selection_info_t info;
      info.mode = ::config::video.encoder.empty() ? "auto" : "explicit";

#ifdef __linux__
      const auto render_device = ::config::video.adapter_name.empty() ?
                                   platf::default_render_device() :
                                   ::config::video.adapter_name;
      info.gpu_driver = platf::render_device_driver(render_device);
#ifdef POLARIS_TESTS
      if (probe_test_hooks && !probe_test_hooks->gpu_driver.empty()) {
        info.gpu_driver = probe_test_hooks->gpu_driver;
      }
#endif

      // The route comes from the stream mode's own state and the capture as that mode fills it, not
      // from the capture setting as written: a Gamescope Stream host can load with capture unset, and
      // a startup probe that planned for a desktop route would advertise AV1 that the launch probe on
      // the portal then takes away. An explicit encoder = vulkan reads the same route for its HDR.
      const auto route = linux_encoder_auto_policy::route_of(
        ::config::video.linux_display.use_cage_compositor,
        ::config::video.linux_display.private_runtime,
        stream_display_policy::canonical_capture_backend(stream_display_policy::capture_filled_for_mode(
          ::config::video.linux_display.stream_mode,
          ::config::video.capture
        ))
      );
      const linux_encoder_auto_policy::codec_settings_t codecs {
        .hevc_mode = ::config::video.hevc_mode,
        .av1_mode = ::config::video.av1_mode,
      };

      if (!::config::video.encoder.empty()) {
        info.policy = "explicit";
        info.preferred_encoder = ::config::video.encoder;
        info.reason = "The encoder is explicitly configured and must pass exact runtime validation.";
        info.vulkan_withholds_hdr =
          linux_encoder_auto_policy::explicit_vulkan_offers_no_hdr(::config::video.encoder, route, codecs);
        return info;
      }

      auto decision = linux_encoder_auto_policy::decide(info.gpu_driver, route, codecs);
#ifndef POLARIS_BUILD_VULKAN
      decision = linux_encoder_auto_policy::decision_without_vulkan_video(decision);
#endif
      info.policy = std::string {decision.policy};
      info.preferred_encoder = std::string {decision.preferred_encoder};
      info.fallback_encoder = std::string {decision.fallback_encoder};
      info.exact_live_probe_required = decision.exact_live_probe_required;
      info.vulkan_withholds_hdr = linux_encoder_auto_policy::vulkan_offers_no_hdr(info.policy);

#ifdef POLARIS_BUILD_VULKAN
      constexpr bool vulkan_built = true;
#else
      constexpr bool vulkan_built = false;
#endif
      info.reason = std::string {
        linux_encoder_auto_policy::reason(info.policy, !info.gpu_driver.empty(), vulkan_built)
      };
#else
      info.policy = ::config::video.encoder.empty() ? "availability_probe" : "explicit";
      info.preferred_encoder = ::config::video.encoder.empty() ? "automatic" : ::config::video.encoder;
      info.fallback_encoder = ::config::video.encoder.empty() ? "next_available" : "";
      info.reason = ::config::video.encoder.empty() ?
                      "Auto is probing the encoders available on this host." :
                      "The encoder is explicitly configured and must pass runtime validation.";
#endif
      return info;
    }

    /** See video.h. Pure, so the wording is testable without a GPU. */
    std::string nvenc_fallback_detail_impl(
      std::string_view preferred_encoder,
      std::string_view selected_encoder,
      std::string_view driver_version
    ) {
      if (preferred_encoder != "nvenc" || selected_encoder == "nvenc" || driver_version.empty()) {
        return {};
      }
      return " NVENC did not start on NVIDIA driver [" + std::string {driver_version} +
             "]; the libav error above names the nvenc API version it required, and a driver "
             "older than that is the usual cause.";
    }

    void finalize_encoder_selection_info(
      encoder_selection_info_t &info,
      std::string_view selected_encoder
    ) {
      info.selected_encoder = std::string {selected_encoder};
      info.fallback_used = !info.preferred_encoder.empty() &&
                           info.preferred_encoder != "automatic" &&
                           info.preferred_encoder != selected_encoder;

      if (info.mode == "explicit" && !info.fallback_used) {
        info.reason = "The explicitly configured encoder passed runtime validation.";
#ifdef __linux__
        if (const auto own = linux_encoder_auto_policy::explicit_encoder_reason(info.selected_encoder, info.vulkan_withholds_hdr); !own.empty()) {
          info.reason = std::string {own};
        }
#endif
      } else if (info.mode == "explicit") {
        info.reason = "The explicitly configured encoder did not pass this legacy non-strict probe; selected [" +
                      info.selected_encoder + "] instead.";
      } else if (info.fallback_used) {
        // A fallback is the one case the Doctor grades encoder selection watch, and so the one case
        // Nova's Android Doctor card can show this reason, in two lines after its own classification
        // and Try first text. The policy sentence runs to about 630 characters on AMD outside labwc
        // and Gamescope Stream, so the fallback opens the reason and the policy sentence follows it.
        // On Gamescope Stream a failed Vulkan Video probe is that case.
        std::string fallback = "Preferred encoder [" + info.preferred_encoder +
                               "] did not satisfy this runtime; selected [" +
                               info.selected_encoder + "] instead.";
        fallback += nvenc_fallback_detail_impl(
          info.preferred_encoder,
          info.selected_encoder,
          info.driver_version
        );
        info.reason = info.reason.empty() ? std::move(fallback) : std::move(fallback) + " " + info.reason;
      } else if (!info.selected_encoder.empty()) {
        info.reason += " Selected [" + info.selected_encoder + "].";
      }
    }

    frame_t make_frame(std::shared_ptr<platf::img_t> image) {
      return frame_t {std::move(image)};
    }

    struct owned_dummy_img_t: platf::img_t {
      ~owned_dummy_img_t() override {
        delete[] data;
      }
    };

    std::shared_ptr<platf::img_t> make_cpu_dummy_img(int width, int height) {
      auto img = std::make_shared<owned_dummy_img_t>();
      img->width = width;
      img->height = height;
      img->pixel_pitch = 4;
      img->row_pitch = width * img->pixel_pitch;
      img->data = new std::uint8_t[static_cast<std::size_t>(height) * img->row_pitch]();
      img->frame_metadata = {
        .transport = platf::frame_transport_e::internal,
        .residency = platf::frame_residency_e::cpu,
        .format = platf::frame_format_e::bgra8,
      };
      return img;
    }

    int nvenc_split_encode_mode_value(nvenc::nvenc_split_encode_mode mode) {
      switch (mode) {
        case nvenc::nvenc_split_encode_mode::disabled:
          return 15;
        case nvenc::nvenc_split_encode_mode::auto_mode:
          return 0;
        case nvenc::nvenc_split_encode_mode::forced:
          return 1;
        case nvenc::nvenc_split_encode_mode::two_way:
          return 2;
        case nvenc::nvenc_split_encode_mode::three_way:
          return 3;
      }

      return 15;
    }

    bool should_apply_nvenc_split_encode_mode(std::string_view encoder_name, std::string_view codec_name) {
#ifdef __linux__
      return encoder_name == "nvenc"sv &&
             (codec_name == "hevc_nvenc"sv || codec_name == "av1_nvenc"sv);
#else
      return false;
#endif
    }

    std::optional<int> nvenc_split_encode_mode_option_value(
      std::string_view encoder_name,
      std::string_view codec_name,
      nvenc::nvenc_split_encode_mode mode
    ) {
      if (!should_apply_nvenc_split_encode_mode(encoder_name, codec_name)) {
        return std::nullopt;
      }

      return nvenc_split_encode_mode_value(mode);
    }

    enum class split_encode_action_e {
      unsupported_encoder_or_codec,
      disabled,
      missing_ffmpeg_option,
      apply
    };

    struct split_encode_decision_t {
      split_encode_action_e decision;
      std::optional<int> ffmpeg_value;
      bool should_warn;
    };

    split_encode_decision_t decide_nvenc_split_encode_mode(
      std::string_view encoder_name,
      std::string_view codec_name,
      nvenc::nvenc_split_encode_mode mode,
      bool has_private_option
    ) {
      if (!should_apply_nvenc_split_encode_mode(encoder_name, codec_name)) {
        return {
          split_encode_action_e::unsupported_encoder_or_codec,
          std::nullopt,
          false
        };
      }

      if (!has_private_option) {
        return {
          mode == nvenc::nvenc_split_encode_mode::disabled ?
            split_encode_action_e::disabled :
            split_encode_action_e::missing_ffmpeg_option,
          std::nullopt,
          mode != nvenc::nvenc_split_encode_mode::disabled
        };
      }

      return {
        split_encode_action_e::apply,
        nvenc_split_encode_mode_option_value(encoder_name, codec_name, mode),
        false
      };
    }

    bool avcodec_context_has_private_option(AVCodecContext *ctx, const char *name) {
      return ctx && av_opt_find(ctx, name, nullptr, 0, AV_OPT_SEARCH_CHILDREN) != nullptr;
    }

    void apply_nvenc_split_encode_mode(
      AVCodecContext *ctx,
      const encoder_t &encoder,
      const encoder_t::codec_t &video_format,
      AVDictionary **options
    ) {
      const auto decision = decide_nvenc_split_encode_mode(
        encoder.name,
        video_format.name,
        config::video.nv.split_encode_mode,
        avcodec_context_has_private_option(ctx, "split_encode_mode")
      );

      if (decision.decision != split_encode_action_e::apply) {
        if (decision.should_warn) {
          BOOST_LOG(warning)
            << "NVENC split-frame encoding was requested, but FFmpeg encoder ["
            << video_format.name << "] does not expose split_encode_mode";
        }
        return;
      }

      av_dict_set_int(options, "split_encode_mode", *decision.ffmpeg_value, 0);
      // 15 is FFmpeg speak for "explicitly off"; without the annotation the line
      // reads as split encoding being applied and triggers false config alarms.
      BOOST_LOG(info)
        << "NVENC split-frame encoding: applying split_encode_mode=" << *decision.ffmpeg_value
        << (config::video.nv.split_encode_mode == nvenc::nvenc_split_encode_mode::disabled ? " (disabled)" : "")
        << " for [" << video_format.name << "]";
    }

#ifdef __linux__
    int dup_compat_fd(int fd) {
      if (fd < 0) {
        return -1;
      }

      return ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    }

    std::shared_ptr<platf::img_t> clone_dmabuf_compat_image(const frame_t &frame) {
      auto *src = dynamic_cast<egl::img_descriptor_t *>(frame.compat_img());
      if (!src) {
        BOOST_LOG(error) << "Expected EGL DMA-BUF compatibility image for Linux frame cloning"sv;
        return {};
      }

      auto clone = std::make_shared<egl::img_descriptor_t>();
      clone->data = src->data;
      clone->width = src->width;
      clone->height = src->height;
      clone->pixel_pitch = src->pixel_pitch;
      clone->row_pitch = src->row_pitch;
      clone->native_device_type = src->native_device_type;
      clone->native_resource = src->native_resource;
      clone->native_fd = src->native_fd;
      clone->frame_timestamp = src->frame_timestamp;
      clone->frame_metadata = src->frame_metadata;
      // The immutable snapshot the consumer accepted, whole: never re-read from the source image,
      // whose provenance belongs to the producer's pool and is reset when it is reused.
      clone->provenance = frame.provenance;
      clone->x = src->x;
      clone->y = src->y;
      clone->src_w = src->src_w;
      clone->src_h = src->src_h;
      clone->serial = src->serial;
      clone->buffer = src->buffer;
      clone->sd = src->sd;
      clone->sequence = src->sequence;
      clone->dmabuf_buffer_key = src->dmabuf_buffer_key;
      clone->requires_producer_lease = src->requires_producer_lease;
      clone->capture_owner = frame.image;

      // Until duplicated, every plane belongs to capture. On a partial
      // failure the clone's destructor may close only its own duplicates.
      std::fill_n(clone->sd.fds, 4, -1);
      for (std::size_t plane = 0; plane < 4; ++plane) {
        if (src->sd.fds[plane] < 0) {
          continue;
        }

        clone->sd.fds[plane] = dup_compat_fd(src->sd.fds[plane]);
        if (clone->sd.fds[plane] < 0) {
          BOOST_LOG(error) << "Failed to duplicate DMA-BUF compatibility image fd for frame conversion"sv;
          return {};
        }
      }

      return clone;
    }

    std::shared_ptr<platf::img_t> make_gpu_dummy_img(int width, int height) {
      auto img = std::make_shared<egl::img_descriptor_t>();
      img->width = width;
      img->height = height;
      img->sequence = 0;
      img->serial = std::numeric_limits<decltype(img->serial)>::max();
      img->dmabuf_buffer_key = 0;
      img->data = nullptr;
      img->frame_metadata = {
        .transport = platf::frame_transport_e::internal,
        .residency = platf::frame_residency_e::gpu,
        .format = platf::frame_format_e::bgra8,
      };

      std::fill_n(img->sd.fds, 4, -1);
      return img;
    }

    std::shared_ptr<platf::img_t> clone_compat_image_for_conversion(const frame_t &frame) {
      if (frame.source_metadata.transport != platf::frame_transport_e::dmabuf || !frame.compat_img()) {
        return {};
      }

      return clone_dmabuf_compat_image(frame);
    }
#else
    std::shared_ptr<platf::img_t> clone_compat_image_for_conversion(const frame_t &frame) {
      (void) frame;
      return {};
    }
#endif

    platf::frame_format_e frame_format_from_pix_fmt(platf::pix_fmt_e pix_fmt) {
      switch (pix_fmt) {
        case platf::pix_fmt_e::yuv420p:
          return platf::frame_format_e::yuv420p;
        case platf::pix_fmt_e::yuv420p10:
          return platf::frame_format_e::yuv420p10;
        case platf::pix_fmt_e::nv12:
          return platf::frame_format_e::nv12;
        case platf::pix_fmt_e::p010:
          return platf::frame_format_e::p010;
        case platf::pix_fmt_e::ayuv:
          return platf::frame_format_e::ayuv;
        case platf::pix_fmt_e::yuv444p16:
          return platf::frame_format_e::yuv444p16;
        case platf::pix_fmt_e::y410:
          return platf::frame_format_e::y410;
        default:
          return platf::frame_format_e::unknown;
      }
    }

    platf::frame_format_e frame_format_from_av_pix_fmt(AVPixelFormat pix_fmt) {
      switch (pix_fmt) {
        case AV_PIX_FMT_BGR0:
        case AV_PIX_FMT_BGRA:
          return platf::frame_format_e::bgra8;
        case AV_PIX_FMT_YUV420P:
          return platf::frame_format_e::yuv420p;
        case AV_PIX_FMT_NV12:
          return platf::frame_format_e::nv12;
        case AV_PIX_FMT_P010:
          return platf::frame_format_e::p010;
        case AV_PIX_FMT_YUV444P16:
          return platf::frame_format_e::yuv444p16;
        default:
          return platf::frame_format_e::unknown;
      }
    }

    int software_frame_input_linesize(const platf::img_t &img, const AVFrame *frame) {
      if (img.row_pitch > 0) {
        return img.row_pitch;
      }

      if (img.pixel_pitch > 0 && img.width > 0) {
        return img.pixel_pitch * img.width;
      }

      if (!frame) {
        return 0;
      }

      const auto linesize = av_image_get_linesize((AVPixelFormat) frame->format, frame->width, 0);
      return linesize > 0 ? linesize : 0;
    }

    std::atomic_bool warned_missing_software_input_stride {false};

    platf::frame_residency_e frame_residency_from_mem_type(platf::mem_type_e mem_type) {
      switch (mem_type) {
        case platf::mem_type_e::system:
          return platf::frame_residency_e::cpu;
        case platf::mem_type_e::vaapi:
        case platf::mem_type_e::dxgi:
        case platf::mem_type_e::cuda:
        case platf::mem_type_e::vulkan:
        case platf::mem_type_e::vulkan_pyrowave:
        case platf::mem_type_e::videotoolbox:
          return platf::frame_residency_e::gpu;
        default:
          return platf::frame_residency_e::unknown;
      }
    }

    std::string_view from_mem_type(platf::mem_type_e mem_type) {
      switch (mem_type) {
        case platf::mem_type_e::system:
          return "system"sv;
        case platf::mem_type_e::vaapi:
          return "vaapi"sv;
        case platf::mem_type_e::dxgi:
          return "dxgi"sv;
        case platf::mem_type_e::cuda:
          return "cuda"sv;
        case platf::mem_type_e::vulkan:
          return "vulkan"sv;
        case platf::mem_type_e::vulkan_pyrowave:
          return "vulkan_pyrowave"sv;
        case platf::mem_type_e::videotoolbox:
          return "videotoolbox"sv;
        default:
          return "unknown"sv;
      }
    }

    std::optional<platf::pix_fmt_e> select_encoder_output_pix_fmt(const encoder_t &encoder, const config_t &config, const sunshine_colorspace_t &colorspace) {
      if (!encoder.platform_formats) {
        return std::nullopt;
      }

      if (config.chromaSamplingType == 1) {
        if (encoder.platform_formats->pix_fmt_yuv444_8bit == platf::pix_fmt_e::unknown &&
            encoder.platform_formats->pix_fmt_yuv444_10bit == platf::pix_fmt_e::unknown) {
          return std::nullopt;
        }

        return (colorspace.bit_depth == 10) ?
                 encoder.platform_formats->pix_fmt_yuv444_10bit :
                 encoder.platform_formats->pix_fmt_yuv444_8bit;
      }

      return (colorspace.bit_depth == 10) ?
               encoder.platform_formats->pix_fmt_10bit :
               encoder.platform_formats->pix_fmt_8bit;
    }

    int hevc_profile_for_input(int bit_depth, int chroma_sampling_type) {
      if (chroma_sampling_type == 1) {
        // HEVC uses the same RExt profile for both 8- and 10-bit YUV 4:4:4.
        return AV_PROFILE_HEVC_REXT;
      }

      return bit_depth == 10 ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
    }

    std::optional<conversion_request_t> make_conversion_request(const encoder_t &encoder, const config_t &config, const sunshine_colorspace_t &colorspace, platf::mem_type_e target_device) {
      auto pix_fmt = select_encoder_output_pix_fmt(encoder, config, colorspace);
      if (!pix_fmt) {
        return std::nullopt;
      }

      auto frame_format = frame_format_from_pix_fmt(*pix_fmt);
      if (frame_format == platf::frame_format_e::unknown) {
        return std::nullopt;
      }

      return conversion_request_t {
        .target_format = frame_format,
        .target_residency = frame_residency_from_mem_type(target_device),
        .target_device = target_device,
      };
    }

#ifdef __linux__
    std::unique_ptr<platf::avcodec_encode_device_t> make_direct_linux_gpu_native_encode_device(const encoder_t &encoder, const config_t &config) {
      if (!encoder.platform_formats) {
        return {};
      }

      switch (encoder.platform_formats->dev_type) {
#ifdef POLARIS_BUILD_CUDA
        case platf::mem_type_e::cuda:
          return cuda::make_avcodec_gl_encode_device(config.width, config.height, 0, 0);
#endif
#ifdef POLARIS_BUILD_VAAPI
        case platf::mem_type_e::vaapi:
          return va::make_avcodec_encode_device(config.width, config.height, 0, 0, true);
#endif
#ifdef POLARIS_BUILD_VULKAN
        case platf::mem_type_e::vulkan:
          return vk::make_avcodec_encode_device_ram(
            config.width,
            config.height,
            ::config::video.adapter_name.empty() ?
              platf::default_render_device() : ::config::video.adapter_name
          );
#endif
        default:
          return {};
      }
    }

    /**
     * @brief Retire whichever GPU-native route produced a failed live conversion.
     *
     * Covers both the windowed override and the headless ext-image-copy
     * transport, so the name is deliberately broader than either one.
     */
    bool handle_linux_gpu_native_conversion_failure(const frame_t &frame) {
      if (!::config::video.linux_display.use_cage_compositor) {
        return false;
      }
      const auto labwc = snapshot_labwc();
      if (!labwc.running) {
        return false;
      }

      // The windowed override is checked first: it is the path that lets an
      // encoder attempt GPU-native conversion at all, so a live failure there
      // has to retire it before the headless transport is considered.
      if (stream_runtime::labwc::should_disable_windowed_gpu_native_after_conversion_failure(
            labwc.state,
            frame.source_metadata
          )) {
        stream_runtime::labwc::update_windowed_gpu_native_probe_result(false);
        stream_stats::update_gpu_native_probe_attempt("windowed", "failed", "frame_conversion", "live_gpu_frame_conversion_failed");
        stream_stats::update_gpu_native_probe_selection("windowed_shm", "windowed_shm");
        BOOST_LOG(warning)
          << "Windowed GPU-native DMA-BUF frame conversion failed; disabling the GPU-native override and reinitializing with SHM/system-memory fallback"sv;
        return true;
      }

      if (!stream_runtime::labwc::should_disable_headless_extcopy_after_conversion_failure(
            labwc.state,
            frame.source_metadata
          )) {
        return false;
      }

      stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "frame_conversion", "live_gpu_frame_conversion_failed");
      stream_stats::update_gpu_native_probe_selection("headless_shm", "headless_shm");
      BOOST_LOG(warning)
        << "Headless ext-image-copy-capture DMA-BUF frame conversion failed; disabling headless DMA-BUF capture and reinitializing with SHM/system-memory fallback"sv;
      return true;
    }

    bool handle_headless_extcopy_initial_conversion_failure() {
      if (!::config::video.linux_display.use_cage_compositor) {
        return false;
      }
      const auto labwc = snapshot_labwc();
      if (!labwc.running) {
        return false;
      }

      if (!stream_runtime::labwc::should_disable_headless_extcopy_after_initial_conversion_failure(
            labwc.state,
            stream_runtime::labwc::cached_headless_extcopy_dmabuf_probe_result()
          )) {
        return false;
      }

      stream_runtime::labwc::update_headless_extcopy_dmabuf_probe_result(false);
      stream_stats::update_gpu_native_probe_attempt("headless_extcopy", "failed", "initial_frame_conversion", "initial_gpu_frame_conversion_failed");
      stream_stats::update_gpu_native_probe_selection("headless_shm", "headless_shm");
      BOOST_LOG(warning)
        << "Headless ext-image-copy-capture DMA-BUF path could not convert the session's initial image; disabling headless DMA-BUF capture and reinitializing with SHM/system-memory fallback"sv;
      return true;
    }
#endif

    std::string_view color_coding_label(const sunshine_colorspace_t &colorspace) {
      switch (colorspace.colorspace) {
        case colorspace_e::bt2020:
          return "HDR (Rec. 2020 + SMPTE 2084 PQ)"sv;
        case colorspace_e::rec601:
          return "SDR (Rec. 601)"sv;
        case colorspace_e::rec709:
          return "SDR (Rec. 709)"sv;
        case colorspace_e::bt2020sdr:
          return "SDR (Rec. 2020)"sv;
        default:
          return "unknown"sv;
      }
    }

    struct hdr_probe_t {
      bool display_hdr = false;
      std::optional<SS_HDR_METADATA> metadata;
    };

    bool hdr_metadata_has_display_primaries(const SS_HDR_METADATA &metadata) {
      for (const auto &primary : metadata.displayPrimaries) {
        if (primary.x == 0 || primary.y == 0) {
          return false;
        }
      }

      return metadata.whitePoint.x != 0 && metadata.whitePoint.y != 0;
    }

    bool hdr_metadata_has_mastering_luminance(const SS_HDR_METADATA &metadata) {
      return metadata.maxDisplayLuminance != 0;
    }

    bool hdr_metadata_is_usable(const SS_HDR_METADATA &metadata) {
      return hdr_metadata_has_display_primaries(metadata) &&
             hdr_metadata_has_mastering_luminance(metadata);
    }

    std::string hdr_metadata_rejection_reason(const SS_HDR_METADATA &metadata) {
      const bool missing_primaries = !hdr_metadata_has_display_primaries(metadata);
      const bool missing_luminance = !hdr_metadata_has_mastering_luminance(metadata);

      if (missing_primaries && missing_luminance) {
        return "display primaries/white point and max display luminance are missing";
      }

      if (missing_primaries) {
        return "display primaries/white point are missing";
      }

      if (missing_luminance) {
        return "max display luminance is missing";
      }

      return "metadata is incomplete";
    }

    void log_hdr_metadata_summary(const SS_HDR_METADATA &metadata) {
      BOOST_LOG(info)
        << "HDR metadata: available=true"
        << " usable="sv << (hdr_metadata_is_usable(metadata) ? "true" : "false")
        << " max_luminance="sv << metadata.maxDisplayLuminance
        << " min_luminance="sv << metadata.minDisplayLuminance
        << " max_cll="sv << metadata.maxContentLightLevel
        << " max_fall="sv << metadata.maxFrameAverageLightLevel;
    }

    hdr_probe_t probe_display_hdr(platf::display_t &disp, const config_t &config) {
      hdr_probe_t probe;
      probe.display_hdr = disp.is_hdr();

      if (config.dynamicRange > 0 && probe.display_hdr) {
        SS_HDR_METADATA metadata {};
        if (disp.get_hdr_metadata(metadata)) {
          log_hdr_metadata_summary(metadata);
          if (hdr_metadata_is_usable(metadata)) {
            probe.metadata = metadata;
          } else {
            BOOST_LOG(warning)
              << "HDR decision: client_dynamic_range="sv << config.dynamicRange
              << " display_hdr=true hdr_metadata_available=false stream_hdr_enabled=false; treating stream as SDR because "
              << hdr_metadata_rejection_reason(metadata);
          }
        } else {
          BOOST_LOG(warning)
            << "HDR decision: client_dynamic_range="sv << config.dynamicRange
            << " display_hdr=true hdr_metadata_available=false stream_hdr_enabled=false; treating stream as SDR because display metadata could not be read"sv;
        }
      }

      return probe;
    }

    hdr_info_t make_hdr_info(const platf::encode_device_t &encode_device) {
      hdr_info_t hdr_info = std::make_unique<hdr_info_raw_t>(false);
      if (!colorspace_is_hdr(encode_device.colorspace)) {
        return hdr_info;
      }

      if (!encode_device.hdr_metadata) {
        BOOST_LOG(error) << "Couldn't send HDR metadata when colorspace selection indicates it should have one"sv;
        return hdr_info;
      }

      hdr_info->metadata = *encode_device.hdr_metadata;
      hdr_info->enabled = true;
      return hdr_info;
    }

    std::string trim_trailing_ascii_whitespace(std::string value) {
      while (!value.empty() && (value.back() == '\n' || value.back() == '\r' || value.back() == ' ' || value.back() == '\t')) {
        value.pop_back();
      }

      return value;
    }

    std::optional<std::filesystem::path> find_command_on_path(std::string_view command_name) {
      if (command_name.empty()) {
        return std::nullopt;
      }

      const auto *path_env = std::getenv("PATH");
      if (!path_env || !*path_env) {
        return std::nullopt;
      }

      std::string path_list {path_env};
      std::size_t start = 0;
      while (start <= path_list.size()) {
        auto end = path_list.find(':', start);
        auto path_entry = path_list.substr(start, end == std::string::npos ? std::string::npos : end - start);

        std::filesystem::path candidate = path_entry.empty() ? std::filesystem::current_path() : std::filesystem::path(path_entry);
        candidate /= command_name;

        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) && !std::filesystem::is_directory(candidate, ec)) {
          return std::filesystem::weakly_canonical(candidate, ec);
        }

        if (end == std::string::npos) {
          break;
        }
        start = end + 1;
      }

      return std::nullopt;
    }

    std::string binary_mtime_cache_key(const std::filesystem::path &binary_path) {
      std::error_code ec;
      auto write_time = std::filesystem::last_write_time(binary_path, ec);
      if (ec) {
        return {};
      }

      auto timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(write_time.time_since_epoch());
      return std::to_string(timestamp.count());
    }

    std::filesystem::path get_driver_version_cache_path() {
      return platf::appdata() / "driver_version_cache.txt";
    }

    bool write_driver_version_cache(
      const std::filesystem::path &cache_path,
      const std::filesystem::path &binary_path,
      std::string_view binary_mtime,
      std::string_view driver_version
    ) {
      std::error_code ec;
      if (!cache_path.parent_path().empty()) {
        std::filesystem::create_directories(cache_path.parent_path(), ec);
        if (ec) {
          return false;
        }
      }

      std::ofstream f(cache_path);
      if (!f) {
        return false;
      }

      f << binary_path.string() << '\n'
        << binary_mtime << '\n'
        << driver_version << '\n';
      return static_cast<bool>(f);
    }

    /**
     * @brief A driver version, or nothing at all.
     *
     * nvidia-smi prints its NVML failure banner to stdout, not stderr, so an
     * unvalidated read stores that sentence as the driver string. The driver
     * cache is keyed on the tool's path and mtime rather than its output, so a
     * banner captured once outlives every restart and permanently defeats the
     * driver-change invalidation in load_encoder_cache. Accept only something
     * shaped like a version.
     */
    std::string parse_nvidia_driver_version(std::string_view reported) {
      auto trimmed = trim_trailing_ascii_whitespace(std::string {reported});
      if (trimmed.empty() || trimmed.size() > 24) {
        return {};
      }

      std::size_t parts = 0;
      std::size_t digits_in_part = 0;
      for (const char character : trimmed) {
        if (character >= '0' && character <= '9') {
          ++digits_in_part;
          continue;
        }
        if (character != '.' || digits_in_part == 0) {
          return {};
        }
        ++parts;
        digits_in_part = 0;
      }
      if (digits_in_part == 0) {
        return {};
      }
      ++parts;

      // major.minor at least, and nothing longer than 610.57.04.01.
      if (parts < 2 || parts > 4) {
        return {};
      }
      return trimmed;
    }

    std::string read_driver_version_cache(
      const std::filesystem::path &cache_path,
      const std::filesystem::path &binary_path,
      std::string_view binary_mtime
    ) {
      std::ifstream f(cache_path);
      if (!f) {
        return {};
      }

      std::string cached_binary_path;
      std::string cached_binary_mtime;
      std::string cached_driver_version;
      std::getline(f, cached_binary_path);
      std::getline(f, cached_binary_mtime);
      std::getline(f, cached_driver_version);

      if (cached_binary_path != binary_path.string() || cached_binary_mtime != binary_mtime) {
        return {};
      }

      // Validate on the way out too, so a cache poisoned by an older build
      // heals on its own instead of staying wrong until nvidia-smi is replaced.
      return parse_nvidia_driver_version(cached_driver_version);
    }

    std::string query_nvidia_driver_version_uncached() {
      std::string driver_version;
      FILE *pipe = popen("nvidia-smi --query-gpu=driver_version --format=csv,noheader 2>/dev/null", "r");
      if (!pipe) {
        return {};
      }

      char buf[128];
      if (fgets(buf, sizeof(buf), pipe)) {
        driver_version = parse_nvidia_driver_version(buf);
      }
      pclose(pipe);
      return driver_version;
    }

    std::string current_nvidia_driver_version() {
      static std::once_flag once;
      static std::string cached_driver_version;

      std::call_once(once, []() {
        auto nvidia_smi_path = find_command_on_path("nvidia-smi");
        std::string nvidia_smi_mtime;
        if (nvidia_smi_path) {
          nvidia_smi_mtime = binary_mtime_cache_key(*nvidia_smi_path);
          if (!nvidia_smi_mtime.empty()) {
            cached_driver_version = read_driver_version_cache(
              get_driver_version_cache_path(),
              *nvidia_smi_path,
              nvidia_smi_mtime
            );
          }
        }

        if (!cached_driver_version.empty()) {
          return;
        }

        cached_driver_version = query_nvidia_driver_version_uncached();
        if (cached_driver_version.empty() || !nvidia_smi_path || nvidia_smi_mtime.empty()) {
          return;
        }

        (void) write_driver_version_cache(
          get_driver_version_cache_path(),
          *nvidia_smi_path,
          nvidia_smi_mtime,
          cached_driver_version
        );
      });

      return cached_driver_version;
    }

    std::string current_encoder_topology_key() {
      std::ostringstream topology;
      const auto output_name = display_device::map_output_name(config::video.output_name);

#ifdef __linux__
      // The backend streams will actually ask for, which a private compositor or a
      // substitution can make different from the saved preference.
      topology << "capture=" << stream_display_policy::capture_for_current_mode();
#else
      topology << "capture=" << config::video.capture;
#endif
      topology << ";encoder=" << config::video.encoder
               << ";adapter=" << config::video.adapter_name
               << ";output=" << output_name;
#ifdef __linux__
      topology << ";cage=" << (config::video.linux_display.use_cage_compositor ? 1 : 0)
               << ";headless=" << (config::video.linux_display.headless_mode ? 1 : 0)
               << ";auto_manage=" << (config::video.linux_display.auto_manage_displays ? 1 : 0);
#endif
      topology << ";displays=";

#ifdef __linux__
      if (config::video.linux_display.use_cage_compositor && config::video.linux_display.headless_mode) {
        topology << "deferred-cage";
        return topology.str();
      }
#endif

      const auto display_names = platf::display_names(platf::mem_type_e::unknown);
      for (std::size_t index = 0; index < display_names.size(); ++index) {
        if (index > 0) {
          topology << ',';
        }
        topology << display_names[index];
      }

      return topology.str();
    }

    template<class T>
    std::string probe_setting(const T &value) {
      if constexpr (requires { value.has_value(); }) {
        return value ? "some:" + probe_setting(*value) : "none";
      } else {
        std::ostringstream text;
        text << std::setprecision(17);
        if constexpr (std::is_enum_v<T>) text << static_cast<int>(value);
        else text << value;
        return text.str();
      }
    }

    std::string encoder_probe_settings(const config::video_t &settings) {
      std::ostringstream key;
      auto add = [&](const auto &... values) {
        ((key << std::quoted(probe_setting(values))), ...);
      };
      const auto published_vaapi = config::vaapi::snapshot();
      add(
        published_vaapi.strict_rc_buffer,
        static_cast<int>(published_vaapi.quality),
        static_cast<int>(published_vaapi.rc),
        published_vaapi.blbrc,
        settings.limit_framerate,
        settings.double_refreshrate,
        settings.qp,
        settings.hevc_mode,
        settings.av1_mode,
        settings.hdr_mode,
        settings.nvenc_tune,
        settings.min_threads,
        settings.sw.sw_preset,
        settings.sw.sw_tune,
        settings.sw.svtav1_preset,
        settings.nv.quality_preset,
        settings.nv.two_pass,
        settings.nv.split_encode_mode,
        settings.nv.vbv_percentage_increase,
        settings.nv.weighted_prediction,
        settings.nv.adaptive_quantization,
        settings.nv.enable_min_qp,
        settings.nv.min_qp_h264,
        settings.nv.min_qp_hevc,
        settings.nv.min_qp_av1,
        settings.nv.h264_cavlc,
        settings.nv.insert_filler_data,
        settings.nv.intra_refresh,
        settings.nv_realtime_hags,
        settings.nv_opengl_vulkan_on_dxgi,
        settings.nv_sunshine_high_power_mode,
        settings.nv_legacy.preset,
        settings.nv_legacy.multipass,
        settings.nv_legacy.h264_coder,
        settings.nv_legacy.aq,
        settings.nv_legacy.vbv_percentage_increase,
        settings.qsv.qsv_preset,
        settings.qsv.qsv_cavlc,
        settings.qsv.qsv_slow_hevc,
        settings.amd.amd_usage_h264,
        settings.amd.amd_usage_hevc,
        settings.amd.amd_usage_av1,
        settings.amd.amd_rc_h264,
        settings.amd.amd_rc_hevc,
        settings.amd.amd_rc_av1,
        settings.amd.amd_enforce_hrd,
        settings.amd.amd_quality_h264,
        settings.amd.amd_quality_hevc,
        settings.amd.amd_quality_av1,
        settings.amd.amd_preanalysis,
        settings.amd.amd_vbaq,
        settings.amd.amd_coder,
        settings.vt.vt_allow_sw,
        settings.vt.vt_require_sw,
        settings.vt.vt_realtime,
        settings.vt.vt_coder,
        settings.vaapi.strict_rc_buffer,
        settings.vk.tune,
        settings.vk.rc_mode,
        settings.capture,
        settings.encoder,
        settings.adapter_name,
        settings.output_name,
        settings.minimum_fps_target,
        settings.color_range,
        settings.max_bitrate,
        settings.linux_display.streaming_output,
        settings.linux_display.primary_output,
        settings.linux_display.auto_manage_displays,
        settings.linux_display.use_cage_compositor,
        settings.linux_display.headless_mode,
        settings.linux_display.prefer_gpu_native_capture,
        settings.linux_display.stream_mode,
        settings.linux_display.private_runtime,
        settings.linux_display.headless_swap_mode,
        settings.fallback_mode,
        settings.display_plan,
        settings.isolated_virtual_display_option,
        settings.browser_streaming
      );
      return key.str();
    }

    /**
     * Whether this route and encoder can give a probe an identity at all, from the inputs
     * current_probe_identity() reads. The encoder_auto line asks it to say why a fresh probe runs.
     */
    bool probe_route_carries_identity(std::string_view backend) {
#ifdef __linux__
      return probe_reuse::route_carries_identity(
        config::video.linux_display.use_cage_compositor,
        stream_display_policy::capture_for_current_mode(),
        backend
      );
#else
      return false;
#endif
    }

    std::optional<probe_reuse::identity_t> current_probe_identity(std::string_view backend) {
#ifdef __linux__
      auto decline = [](std::string_view reason) -> std::optional<probe_reuse::identity_t> {
        BOOST_LOG(debug) << "Encoder probe requires live validation: " << reason;
        return std::nullopt;
      };
      // Only the owned private compositor currently provides a live,
      // generation-bound topology observation, and only NVENC binds provider
      // evidence to it. Desktop/portal/unknown routes keep probing until they
      // implement an equally strong identity contract.
      if (!probe_route_carries_identity(backend)) return decline("capture route or encoder carries no probe identity");
#ifdef POLARIS_TESTS
      // A test identity stands in for the provider and hardware observation below, not for the
      // route, so a test sees the reuse the real gate gives on the route it sets up.
      if (probe_test_hooks) return probe_test_hooks->identity;
#endif
      if (!probe_drivers || !probe_drivers->has_capture_routes()) return decline("retained provider proof unavailable");
      // Require actual provider evidence, collected before probe owners died.
      if (!probe_drivers->contains_provider("libnvidia-encode.so") ||
          !probe_drivers->contains_provider("libcuda.so")) return decline("NVENC or CUDA provider unavailable");
      const auto providers = probe_drivers->current_key();
      const auto selection = platf::encoder_probe_identity::provider_selection_key();
      if (!providers) return decline("retained provider identity or loader generation changed");
      if (!selection) return decline("provider discovery identity unavailable");
      // Both private WLR RAM capture and GL/CUDA DMA-BUF conversion use EGL.
      // GLX is a separate frontend and need not be loaded on this route. The
      // retained closure still includes every actual GL/GLX provider in use.
      if (!probe_drivers->contains_provider("libEGL_nvidia.so")) return decline("NVIDIA EGL provider unavailable");
      const auto topology = stream_runtime::labwc::encoder_probe_topology();
      if (!topology) return decline("owned capture topology unavailable");
      const auto render = config::video.adapter_name.empty() ?
                            platf::default_render_device() : config::video.adapter_name;
      const auto hardware = platf::encoder_probe_identity::observe(render);
      if (!hardware) return decline("live GPU or kernel driver identity unavailable");
      return probe_reuse::identity_t {hardware->gpu, hardware->driver + *providers + *selection, *topology,
                                      encoder_probe_settings(config::video)};
#else
#ifdef POLARIS_TESTS
      if (probe_test_hooks) return probe_test_hooks->identity;
#endif
      return std::nullopt;
#endif
    }

    std::chrono::milliseconds reset_display_retry_delay(int attempt) {
      const auto shift = std::clamp(attempt, 0, 2);
      return std::min(50ms * (1 << shift), 200ms);
    }

    std::optional<int> clamp_display_index(int requested_index, std::size_t display_count) {
      if (display_count == 0) {
        return std::nullopt;
      }

      const auto max_index = static_cast<int>(std::min(
        display_count - 1,
        static_cast<std::size_t>(std::numeric_limits<int>::max())
      ));
      return std::clamp(requested_index, 0, max_index);
    }

  }  // namespace

  /**
   * @brief Check if we can allow probing for the encoders.
   * @return True if there should be no issues with the probing, false if we should prevent it.
   */
  bool allow_encoder_probing() {
    const auto devices {display_device::enumerate_devices()};

    // // If there are no devices, then either the API is not working correctly or OS does not support the lib.
    // // Either way we should not block the probing in this case as we can't tell what's wrong.
    // if (devices.empty()) {
    //   return true;
    // }

    if (devices.empty()) {
      #ifdef _WIN32
      // We'll create a temporary virtual display for probing anyways.
      if (proc::vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
        return false;
      }
      #endif
        return true;
    }

    // Since Windows 11 24H2, it is possible that there will be no active devices present
    // for some reason (probably a bug). Trying to probe encoders in such a state locks/breaks the DXGI
    // and also the display device for Windows. So we must have at least 1 active device.
    const bool at_least_one_device_is_active = std::any_of(std::begin(devices), std::end(devices), [](const auto &device) {
      // If device has additional info, it is active.
      return static_cast<bool>(device.m_info);
    });

    if (at_least_one_device_is_active) {
      return true;
    }

    BOOST_LOG(error) << "No display devices are active at the moment! Cannot probe the encoders.";
    return false;
  }

  void free_ctx(AVCodecContext *ctx) {
    avcodec_free_context(&ctx);
  }

  void free_frame(AVFrame *frame) {
    av_frame_free(&frame);
  }

  void free_buffer(AVBufferRef *ref) {
    av_buffer_unref(&ref);
  }

  namespace nv {

    enum class profile_h264_e : int {
      high = 2,  ///< High profile
      high_444p = 3,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 0,  ///< Main profile
      main_10 = 1,  ///< Main 10 profile
      rext = 2,  ///< Rext profile
    };

  }  // namespace nv

  namespace qsv {

    enum class profile_h264_e : int {
      high = 100,  ///< High profile
      high_444p = 244,  ///< High 4:4:4 Predictive profile
    };

    enum class profile_hevc_e : int {
      main = 1,  ///< Main profile
      main_10 = 2,  ///< Main 10 profile
      rext = 4,  ///< RExt profile
    };

    enum class profile_av1_e : int {
      main = 1,  ///< Main profile
      high = 2,  ///< High profile
    };

  }  // namespace qsv

  util::Either<avcodec_buffer_t, int> dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);
  util::Either<avcodec_buffer_t, int> vulkan_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *);

  class avcodec_software_encode_device_t: public platf::avcodec_encode_device_t {
  public:
    int convert(platf::img_t &img) override {
      // If we need to add aspect ratio padding, we need to scale into an intermediate output buffer
      bool requires_padding = (sw_frame->width != sws_output_frame->width || sw_frame->height != sws_output_frame->height);

      const auto input_linesize = software_frame_input_linesize(img, sws_input_frame.get());
      if (!img.data || input_linesize <= 0) {
        BOOST_LOG(error)
          << "Software frame converter received invalid CPU frame"
          << " data="sv << (img.data ? "present"sv : "missing"sv)
          << " row_pitch="sv << img.row_pitch
          << " pixel_pitch="sv << img.pixel_pitch
          << " img="sv << img.width << 'x' << img.height
          << " src_fmt="sv << av_get_pix_fmt_name((AVPixelFormat) sws_input_frame->format)
          << " src="sv << sws_input_frame->width << 'x' << sws_input_frame->height;
        return -1;
      }

      if (img.row_pitch <= 0 && !warned_missing_software_input_stride.exchange(true)) {
        BOOST_LOG(warning)
          << "Software frame converter received a CPU frame without row pitch; inferred stride ["
          << input_linesize << "] for format ["
          << av_get_pix_fmt_name((AVPixelFormat) sws_input_frame->format)
          << "]";
      }

      // Setup the input frame using the caller's img_t
      sws_input_frame->data[0] = img.data;
      sws_input_frame->linesize[0] = input_linesize;

      // Perform color conversion and scaling to the final size
      auto status = sws_scale_frame(sws.get(), requires_padding ? sws_output_frame.get() : sw_frame.get(), sws_input_frame.get());
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        auto *dst_frame = requires_padding ? sws_output_frame.get() : sw_frame.get();
        BOOST_LOG(error)
          << "Couldn't scale frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status)
          << " src_fmt="sv << av_get_pix_fmt_name((AVPixelFormat) sws_input_frame->format)
          << " src="sv << sws_input_frame->width << 'x' << sws_input_frame->height
          << " src_stride="sv << sws_input_frame->linesize[0]
          << " dst_fmt="sv << av_get_pix_fmt_name((AVPixelFormat) dst_frame->format)
          << " dst="sv << dst_frame->width << 'x' << dst_frame->height
          << " dst_stride0="sv << dst_frame->linesize[0];
        return -1;
      }

      // If we require aspect ratio padding, copy the output frame into the final padded frame
      if (requires_padding) {
        auto fmt_desc = av_pix_fmt_desc_get((AVPixelFormat) sws_output_frame->format);
        auto planes = av_pix_fmt_count_planes((AVPixelFormat) sws_output_frame->format);
        for (int plane = 0; plane < planes; plane++) {
          auto shift_h = plane == 0 ? 0 : fmt_desc->log2_chroma_h;
          auto shift_w = plane == 0 ? 0 : fmt_desc->log2_chroma_w;
          auto offset = ((offsetW >> shift_w) * fmt_desc->comp[plane].step) + (offsetH >> shift_h) * sw_frame->linesize[plane];

          // Copy line-by-line to preserve leading padding for each row
          for (int line = 0; line < sws_output_frame->height >> shift_h; line++) {
            memcpy(sw_frame->data[plane] + offset + (line * sw_frame->linesize[plane]), sws_output_frame->data[plane] + (line * sws_output_frame->linesize[plane]), (size_t) (sws_output_frame->width >> shift_w) * fmt_desc->comp[plane].step);
          }
        }
      }

      // If frame is not a software frame, it means we still need to transfer from main memory
      // to vram memory
      if (frame->hw_frames_ctx) {
        auto status = av_hwframe_transfer_data(frame, sw_frame.get(), 0);
        if (status < 0) {
          char string[AV_ERROR_MAX_STRING_SIZE];
          BOOST_LOG(error) << "Failed to transfer image data to hardware frame: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
          return -1;
        }
      }

      return 0;
    }

    int set_frame(AVFrame *frame, AVBufferRef *hw_frames_ctx) override {
      this->frame = frame;

      // If it's a hwframe, allocate buffers for hardware
      if (hw_frames_ctx) {
        hw_frame.reset(frame);

        if (av_hwframe_get_buffer(hw_frames_ctx, frame, 0)) {
          return -1;
        }
      } else {
        sw_frame.reset(frame);
      }

      return 0;
    }

    void apply_colorspace() override {
      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);
      sws_setColorspaceDetails(sws.get(), sws_getCoefficients(SWS_CS_DEFAULT), 0, sws_getCoefficients(avcodec_colorspace.software_format), avcodec_colorspace.range - 1, 0, 1 << 16, 1 << 16);
    }

    /**
     * When preserving aspect ratio, ensure that padding is black
     */
    void prefill() {
      auto frame = sw_frame ? sw_frame.get() : this->frame;
      auto status = av_frame_get_buffer(frame, 0);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error)
          << "Failed to allocate destination frame buffer for software encode path: "sv
          << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status)
          << " format="sv << av_get_pix_fmt_name((AVPixelFormat) frame->format)
          << " size="sv << frame->width << 'x' << frame->height;
        return;
      }

      status = av_frame_make_writable(frame);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error)
          << "Failed to make destination frame writable for software encode path: "sv
          << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status)
          << " format="sv << av_get_pix_fmt_name((AVPixelFormat) frame->format)
          << " size="sv << frame->width << 'x' << frame->height;
        return;
      }

      ptrdiff_t linesize[4] = {frame->linesize[0], frame->linesize[1], frame->linesize[2], frame->linesize[3]};
      av_image_fill_black(frame->data, linesize, (AVPixelFormat) frame->format, frame->color_range, frame->width, frame->height);
    }

    int init(int in_width, int in_height, AVFrame *frame, AVPixelFormat format, bool hardware) {
      // If the device used is hardware, yet the image resides on main memory
      if (hardware) {
        sw_frame.reset(av_frame_alloc());

        sw_frame->width = frame->width;
        sw_frame->height = frame->height;
        sw_frame->format = format;
      } else {
        this->frame = frame;
      }

      // Fill aspect ratio padding in the destination frame
      prefill();

      auto out_width = frame->width;
      auto out_height = frame->height;

      // Ensure aspect ratio is maintained
      auto scalar = std::fminf((float) out_width / in_width, (float) out_height / in_height);
      out_width = in_width * scalar;
      out_height = in_height * scalar;

      sws_input_frame.reset(av_frame_alloc());
      sws_input_frame->width = in_width;
      sws_input_frame->height = in_height;
      sws_input_frame->format = AV_PIX_FMT_BGR0;

      sws_output_frame.reset(av_frame_alloc());
      sws_output_frame->width = out_width;
      sws_output_frame->height = out_height;
      sws_output_frame->format = format;
      if (out_width != frame->width || out_height != frame->height) {
        auto status = av_frame_get_buffer(sws_output_frame.get(), 0);
        if (status < 0) {
          char string[AV_ERROR_MAX_STRING_SIZE];
          BOOST_LOG(error)
            << "Failed to allocate intermediate scaling frame for software encode path: "sv
            << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status)
            << " format="sv << av_get_pix_fmt_name((AVPixelFormat) sws_output_frame->format)
            << " size="sv << sws_output_frame->width << 'x' << sws_output_frame->height;
          return -1;
        }

        status = av_frame_make_writable(sws_output_frame.get());
        if (status < 0) {
          char string[AV_ERROR_MAX_STRING_SIZE];
          BOOST_LOG(error)
            << "Failed to make intermediate scaling frame writable for software encode path: "sv
            << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status)
            << " format="sv << av_get_pix_fmt_name((AVPixelFormat) sws_output_frame->format)
            << " size="sv << sws_output_frame->width << 'x' << sws_output_frame->height;
          return -1;
        }
      }

      // Result is always positive
      offsetW = (frame->width - out_width) / 2;
      offsetH = (frame->height - out_height) / 2;

      sws.reset(sws_alloc_context());
      if (!sws) {
        return -1;
      }

      AVDictionary *options {nullptr};
      av_dict_set_int(&options, "srcw", sws_input_frame->width, 0);
      av_dict_set_int(&options, "srch", sws_input_frame->height, 0);
      av_dict_set_int(&options, "src_format", sws_input_frame->format, 0);
      av_dict_set_int(&options, "dstw", sws_output_frame->width, 0);
      av_dict_set_int(&options, "dsth", sws_output_frame->height, 0);
      av_dict_set_int(&options, "dst_format", sws_output_frame->format, 0);
      av_dict_set_int(&options, "sws_flags", SWS_LANCZOS | SWS_ACCURATE_RND, 0);
      av_dict_set_int(&options, "threads", config::video.min_threads, 0);

      auto status = av_opt_set_dict(sws.get(), &options);
      av_dict_free(&options);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to set SWS options: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      status = sws_init_context(sws.get(), nullptr, nullptr);
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to initialize SWS: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      return 0;
    }

    // Store ownership when frame is hw_frame
    avcodec_frame_t hw_frame;

    avcodec_frame_t sw_frame;
    avcodec_frame_t sws_input_frame;
    avcodec_frame_t sws_output_frame;
    sws_t sws;

    // Offset of input image to output frame in pixels
    int offsetW;
    int offsetH;
  };

  template<typename Device>
  class encode_device_frame_converter_t: public frame_converter_t {
  public:
    encode_device_frame_converter_t(std::string_view converter_name, std::unique_ptr<Device> device, conversion_request_t request):
        converter_name {converter_name},
        device_ {std::move(device)},
        request_ {request} {
    }

    std::string_view name() const override {
      return converter_name;
    }

    bool supports(const frame_t &src, const conversion_request_t &request) const override {
      return device_ &&
             src.valid() &&
             request.target_format == request_.target_format &&
             request.target_residency == request_.target_residency &&
             request.target_device == request_.target_device;
    }

    int convert(frame_t &frame, const conversion_request_t &request) override {
      if (!supports(frame, request)) {
        BOOST_LOG(error)
          << "Frame converter "sv << logging::bracket(std::string(converter_name))
          << " does not support frame conversion request: target_device="sv << from_mem_type(request.target_device)
          << " target_residency="sv << platf::from_frame_residency(request.target_residency)
          << " target_format="sv << platf::from_frame_format(request.target_format);
        return -1;
      }

      auto owned_compat_img = clone_compat_image_for_conversion(frame);
      auto *compat_img = frame.compat_img();
      if (owned_compat_img) {
        compat_img = owned_compat_img.get();
      } else if (frame.source_metadata.transport == platf::frame_transport_e::dmabuf && frame.compat_img()) {
        BOOST_LOG(error)
          << "Frame converter "sv << logging::bracket(std::string(converter_name))
          << " could not duplicate the DMA-BUF compatibility image for isolated conversion";
        return -1;
      }

      if (!compat_img) {
        BOOST_LOG(error)
          << "Frame converter "sv << logging::bracket(std::string(converter_name))
          << " requires a compatibility image for this conversion path";
        return -1;
      }

      if (const auto status = device_->convert(*compat_img); status != 0) {
        // A device that can never read what this capture hands it says so, and the stream ends once
        // instead of a session being built again for every frame. Anything else fails this frame.
        return status == platf::convert_capture_unreadable ? convert_session_is_over : -1;
      }

      frame.apply_conversion_result(request);
      auto native_device_type = device_->native_output_device_type();
      if (native_device_type != platf::mem_type_e::unknown) {
        frame.native.device_type = native_device_type;
      }
      frame.native.resource = device_->native_output_resource();
      frame.native.fd = device_->native_output_fd();
      if (request.target_residency == platf::frame_residency_e::gpu &&
          (frame.native.resource != nullptr || frame.native.fd >= 0)) {
        frame.cpu_data = nullptr;
      }
      return 0;
    }

    Device *device() const {
      return device_.get();
    }

  private:
    std::string_view converter_name;
    std::unique_ptr<Device> device_;
    conversion_request_t request_;
  };

  enum flag_e : uint32_t {
    DEFAULT = 0,  ///< Default flags
    PARALLEL_ENCODING = 1 << 1,  ///< Capture and encoding can run concurrently on separate threads
    H264_ONLY = 1 << 2,  ///< When HEVC is too heavy
    LIMITED_GOP_SIZE = 1 << 3,  ///< Some encoders don't like it when you have an infinite GOP_SIZE. e.g. VAAPI
    SINGLE_SLICE_ONLY = 1 << 4,  ///< Never use multiple slices. Older intel iGPU's ruin it for everyone else
    CBR_WITH_VBR = 1 << 5,  ///< Use a VBR rate control mode to simulate CBR
    RELAXED_COMPLIANCE = 1 << 6,  ///< Use FF_COMPLIANCE_UNOFFICIAL compliance mode
    NO_RC_BUF_LIMIT = 1 << 7,  ///< Don't set rc_buffer_size
    REF_FRAMES_INVALIDATION = 1 << 8,  ///< Support reference frames invalidation
    ALWAYS_REPROBE = 1 << 9,  ///< This is an encoder of last resort and we want to aggressively probe for a better one
    YUV444_SUPPORT = 1 << 10,  ///< Encoder may support 4:4:4 chroma sampling depending on hardware
    ASYNC_TEARDOWN = 1 << 11,  ///< Encoder supports async teardown on a different thread
    NO_AV1 = 1 << 12,  ///< Do not probe AV1 even if the platform exposes an AV1 codec.
  };

  bool ffmpeg_nvenc_runtime_bitrate_supported(
      std::string_view encoder_name,
      std::string_view codec_name) {
    return encoder_name == "nvenc"sv &&
      (codec_name == "h264_nvenc"sv ||
       codec_name == "hevc_nvenc"sv ||
       codec_name == "av1_nvenc"sv);
  }

  class avcodec_encode_session_t: public encode_session_t {
  public:
    avcodec_encode_session_t() = default;

    avcodec_encode_session_t(
      avcodec_ctx_t &&avcodec_ctx,
      std::unique_ptr<encode_device_frame_converter_t<platf::avcodec_encode_device_t>> converter,
      conversion_request_t conversion_request,
      int inject,
      bool runtime_bitrate_supported
    ):
        avcodec_ctx {std::move(avcodec_ctx)},
        converter {std::move(converter)},
        conversion_request {conversion_request},
        inject {inject},
        runtime_bitrate_supported {runtime_bitrate_supported} {
    }

    avcodec_encode_session_t(avcodec_encode_session_t &&other) noexcept = default;

    ~avcodec_encode_session_t() {
      retire_bitrate_observations();
      if (!avcodec_ctx) {
        converter.reset();
        return;
      }

      const bool vulkan_codec = avcodec_ctx->codec && avcodec_ctx->codec->name &&
                                std::string_view {avcodec_ctx->codec->name}.ends_with("_vulkan"sv);
      if (vulkan_codec) {
        BOOST_LOG(info) << (frame_submitted ?
          "Vulkan encoder teardown: draining codec"sv :
          "Vulkan encoder teardown: skipping drain; no frame was accepted"sv);
      }

      // Some hardware encoders cannot flush an initialized session that never
      // accepted a frame (for example, capture aborting before its first frame).
      const auto flush_status = frame_submitted ? avcodec_send_frame(avcodec_ctx.get(), nullptr) : AVERROR_EOF;
      int drain_status = flush_status;
      std::size_t drained_packets = 0;
      if (flush_status == 0) {
        packet_raw_avcodec pkt;
        while ((drain_status = avcodec_receive_packet(avcodec_ctx.get(), pkt.av_packet)) == 0) {
          drained_packets++;
          if (vrr_trace::enabled() && trace_encoder) {
            const auto match = trace_submissions.take(pkt.frame_index(), trace_encoder, false);
            auto e = vrr_trace::event_t("drain_output_discarded").u("encoder", trace_encoder).i("output_pts", pkt.frame_index())
              .u("submission", match ? match->id : 0).i("packet_flags", pkt.av_packet->flags).u("drain_order", drained_packets);
            vrr_trace::record(e);
          }
        }
      }
      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("encoder_drain_result").u("encoder", trace_encoder)
        .i("flush_status", flush_status).i("drain_status", drain_status).u("discarded_outputs", drained_packets));

      if (vulkan_codec) {
        BOOST_LOG(info) << "Vulkan encoder teardown: codec drain complete packets="sv
                        << drained_packets << " status="sv << drain_status;
        BOOST_LOG(info) << "Vulkan encoder teardown: closing codec context"sv;
      }

      // Close the codec before its converter. Hardware codecs can retain
      // picture views and synchronization objects until avcodec_free_context().
      // The converter's AVFrame reference keeps the hardware device alive so
      // platform-owned conversion resources remain safe to release afterward.
      avcodec_ctx.reset();

      if (vulkan_codec) {
        BOOST_LOG(info) << "Vulkan encoder teardown: codec context closed; releasing converter"sv;
      }
      converter.reset();

      if (vulkan_codec) {
        BOOST_LOG(info) << "Vulkan encoder teardown: complete"sv;
      }
    }

    // Replacing a live session must use its ordered destructor.
    avcodec_encode_session_t &operator=(avcodec_encode_session_t &&other) = delete;

    int convert(frame_t &frame) override {
      if (!converter) {
        return -1;
      }

      return converter->convert(frame, conversion_request);
    }

    platf::avcodec_encode_device_t *device() const {
      return converter ? converter->device() : nullptr;
    }

    void request_idr_frame() override {
      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("idr_api_request").u("encoder", trace_encoder).s("backend", "avcodec"));
      if (auto *encode_device = device(); encode_device && encode_device->frame) {
        auto &frame = encode_device->frame;
        frame->pict_type = AV_PICTURE_TYPE_I;
        frame->flags |= AV_FRAME_FLAG_KEY;
      }
    }

    void request_normal_frame() override {
      if (auto *encode_device = device(); encode_device && encode_device->frame) {
        auto &frame = encode_device->frame;
        frame->pict_type = AV_PICTURE_TYPE_NONE;
        frame->flags &= ~AV_FRAME_FLAG_KEY;
      }
    }

    void invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("ref_invalidation_api_request").u("encoder", trace_encoder)
        .i("first_frame", first_frame).i("last_frame", last_frame).s("backend", "avcodec").s("outcome", "unsupported_requests_idr"));
      BOOST_LOG(error) << "Encoder doesn't support reference frame invalidation";
      request_idr_frame();
    }

    bool supports_runtime_bitrate_update() const override {
      return runtime_bitrate_supported;
    }

    bitrate_update_e update_bitrate(int new_bitrate_kbps) override {
      if (!runtime_bitrate_supported || !avcodec_ctx || new_bitrate_kbps <= 0 ||
          new_bitrate_kbps > std::numeric_limits<int>::max() / 1000) {
        return bitrate_update_e::rejected;
      }

      // FFmpeg's NVENC reconfigure callback does not report whether
      // nvEncReconfigureEncoder() succeeded. Recreate only the encoder session
      // with the requested bitrate; a successful avcodec open then becomes the
      // authoritative application acknowledgement.
      return bitrate_update_e::recreate_session;
    }

    void retire_bitrate_observations() noexcept override {
      if (bitrate_observations) bitrate_observations->retire();
    }

    // Default move transfers the sole owning pointer; moved-from destruction
    // cannot retire the moved-to codec's metadata. No per-frame allocation.
    std::unique_ptr<bitrate_application::adapter_t> bitrate_observations;

    avcodec_ctx_t avcodec_ctx;
    std::unique_ptr<encode_device_frame_converter_t<platf::avcodec_encode_device_t>> converter;
    conversion_request_t conversion_request;

    std::shared_ptr<std::vector<packet_raw_t::replace_t>> replacements = std::make_shared<std::vector<packet_raw_t::replace_t>>();
    bool frame_submitted = false;
    bool filler_stripped = false;
    /// Source-time pacing only: each submission's emitted time by PTS, so delayed output keeps ITS time.
    std::optional<vrr_pacing::submission_times_t> source_submissions;

    cbs::nal_t sps;
    cbs::nal_t vps;

    // inject sps/vps data into idr pictures
    int inject;
    bool runtime_bitrate_supported = false;
  };

#ifdef POLARIS_BUILD_PYROWAVE
  /**
   * @brief A session that hands captured frames to the compute codec.
   *
   * The frame is encoded in convert(), not in encode(), because convert() is the call that is given
   * one. That is the same split NVENC uses, where convert() fills the encoder's input surface and
   * encode_frame() collects the result.
   *
   * There is nothing to invalidate and no IDR to request: every frame is a keyframe, so a client
   * asking for one is asking for what it is already getting, and a reference frame it could report
   * as lost does not exist.
   */
  class pyrowave_encode_session_t: public encode_session_t {
  public:
    pyrowave_encode_session_t(std::unique_ptr<pyrowave_encode::session_t> session, int framerate,
                              int bitrate_kbps, pyrowave_encode::dynamic_range_e range):
        session {std::move(session)},
        framerate {framerate > 0 ? framerate : 60},
        max_frame_bytes {frame_budget(bitrate_kbps, framerate > 0 ? framerate : 60)},
        range {range} {
    }

    /**
     * The bytes one frame may occupy at a bitrate, which is the whole of this codec's rate control.
     *
     * Every frame stands alone, so there is no group of pictures to spend a budget across and no
     * averaging window to catch up in: a frame gets what it gets.
     */
    static std::size_t frame_budget(int bitrate_kbps, int framerate) {
      const auto bits_per_frame = static_cast<std::size_t>(std::max(bitrate_kbps, 1)) * 1000 / static_cast<std::size_t>(framerate);
      return std::max<std::size_t>(bits_per_frame / 8, 4096);
    }

    /**
     * Yes, and more cheaply than any other encoder here.
     *
     * Changing an inter-frame encoder's bitrate mid-stream means reopening it or waiting out a
     * group of pictures, because the frames already sent are what the next ones are predicted from.
     * This codec predicts nothing. The budget is read fresh for each frame, so a new one takes
     * effect on the very next frame with no keyframe to request and nothing to rebuild.
     */
    bool supports_runtime_bitrate_update() const override {
      return true;
    }

    bool supports_in_place_bitrate_update() const override {
      return true;
    }

    int minimum_in_place_bitrate_kbps() const override {
      // frame_budget() clamps to 4096 bytes. Do not trade that unchanged
      // minimum for extra parity as if the video allocation had fallen.
      return static_cast<int>(std::min<std::int64_t>(std::numeric_limits<int>::max(),
        (std::int64_t {4096} * 8 * std::max(framerate, 1) + 999) / 1000));
    }

    bitrate_update_e update_bitrate(int new_bitrate_kbps) override {
      if (new_bitrate_kbps <= 0) {
        return bitrate_update_e::rejected;
      }

      const auto budget = frame_budget(new_bitrate_kbps, framerate);
      if (budget == max_frame_bytes) {
        return bitrate_update_e::applied;
      }

      BOOST_LOG(debug) << "PyroWave: "sv << new_bitrate_kbps << " kbps is "sv << budget
                       << " bytes a frame, from "sv << max_frame_bytes;
      max_frame_bytes = budget;
      return bitrate_update_e::applied;
    }

    int convert(frame_t &frame) override {
      // PYROWORK01 BEGIN
      // Includes every early failure/unsupported path; do not touch codec flags.
      work_observations.discard_buffer();
      // PYROWORK01 END
      if (!session) {
        return -1;
      }

      // Where capture left it, whenever capture can leave it on the GPU. This is the whole cost of
      // the other path: a full frame copied into memory the GPU can read, sixty times a second,
      // which at a mirrored ultrawide is four milliseconds of every frame's budget.
      //
      // Both halves of the test matter. Two backends here say a frame is a dmabuf while its residency
      // says it is in host memory, because they read it back with the GPU and hand over the copy;
      // asking transport alone would have sent those frames down this path, found no descriptor to
      // read, and failed the session on its first frame. And a frame that claims both and still has
      // no descriptor is a backend disagreeing with itself, so it goes down the copying path rather
      // than ending the stream.
      const bool lives_on_the_gpu = frame.transport() == platf::frame_transport_e::dmabuf &&
                                    frame.residency() == platf::frame_residency_e::gpu &&
                                    frame.compat_img();
      if (lives_on_the_gpu) {
        pyrowave_encode::dmabuf_t buffer;
        if (pyrowave_encode::dmabuf_from_frame(*frame.compat_img(), buffer)) {
          // A format with no reading in this codec is not a frame that went wrong. Capture produces
          // one format for as long as the display keeps its mode, and a frame on the GPU has no host
          // copy to fall back to, so every later frame and every rebuilt session meets the same
          // answer. KDE composites HDR into sixteen bit float, which is the one that arrives here.
          if (!pyrowave_encode::can_read_dmabuf_format(buffer.fourcc)) {
            if (!complained_about_import) {
              complained_about_import = true;
              BOOST_LOG(error) << "PyroWave: capture is handing over a dmabuf in a format this codec "sv
                               << "cannot read ("sv << util::view(buffer.fourcc) << ", fourcc "sv
                               << buffer.fourcc << "); ending the stream, because that does not change "sv
                               << "while the display keeps its mode. A KDE desktop in HDR composites "sv
                               << "sixteen bit float, which this codec cannot read: turn HDR off on the "sv
                               << "host display, or capture by another route, to use PyroWave there"sv;
            }
            return convert_session_is_over;
          }
          // PYROWORK01 BEGIN
          // Shadow only for this work: the exact local value is both captured
          // and passed by the unchanged backend expression below.
          const auto max_frame_bytes = this->max_frame_bytes;
          auto work = work_observations.begin_work(pyrowave_work::kind_e::imported, max_frame_bytes);
          // PYROWORK01 END
          if (!session->encode_imported(buffer, max_frame_bytes)) {
            // PYROWORK01 BEGIN
            work_observations.discard_buffer();
            // PYROWORK01 END
            if (!complained_about_import) {
              complained_about_import = true;
              BOOST_LOG(error) << "PyroWave: a captured frame on the GPU could not be encoded; the "sv
                               << "reason is above this line"sv;
            }
            return -1;
          }
          converted_since_last_packet = true;
          // PYROWORK01 BEGIN
          work_observations.complete_work(std::move(work), true, session->bitstream());
          // PYROWORK01 END
          return session->bitstream().empty() ? -1 : 0;
        }
        if (!complained_about_import) {
          complained_about_import = true;
          BOOST_LOG(warning) << "PyroWave: capture says this frame is on the GPU and does not describe "sv
                             << "how, so it is being copied instead"sv;
        }
      }

      if (!frame.cpu_data || frame.row_pitch <= 0) {
        // The frame Polaris primes an encoder with, before capture has produced one. On the path
        // where frames arrive as a dmabuf it carries no pixels at all: no host buffer, because the
        // frames that follow will live on the GPU, and no descriptors, because capture has not filled
        // one in yet. There is nothing here to read and nothing wrong, so the picture it stands for
        // is made rather than read.
        //
        // Getting this wrong is not subtle. Returning a failure tears the session down and the host
        // builds another, which it did forty thousand times in ten seconds before this existed.
        // PYROWORK01 BEGIN
        const auto max_frame_bytes = this->max_frame_bytes;
        auto work = work_observations.begin_work(pyrowave_work::kind_e::blank_primer, max_frame_bytes);
        // PYROWORK01 END
        if (!session->encode_blank(max_frame_bytes)) {
          // PYROWORK01 BEGIN
          work_observations.discard_buffer();
          // PYROWORK01 END
          // A ten bit session that cannot make its own black frame cannot make any frame, and the
          // session built to replace it would fail here identically.
          return convert_session_is_over;
        }
        converted_since_last_packet = true;
        // PYROWORK01 BEGIN
        work_observations.complete_work(std::move(work), true, session->bitstream());
        // PYROWORK01 END
        return session->bitstream().empty() ? -1 : 0;
      }

      // A frame nobody described. Two different things produce one, and they need opposite answers.
      //
      // One is the dummy image Polaris primes an encoder with: it never came from capture, so nothing
      // published metadata for it. The other is a backend that fills metadata in for nothing it
      // captures. X11 is one of those, and it says nothing about any frame, real or dummy.
      //
      // Which this is can be decided from the session rather than the frame. A ten bit session can
      // only exist where the captured display is in HDR, which is refused outright otherwise, and
      // every backend that can capture such a display publishes a format. So in a ten bit session an
      // unclaimed frame is the primer, and it is encoded black.
      //
      // In an eight bit session it is read as BGRA, as it always was, because that is what it is: on
      // X11 it is the real picture, and the primer is a cleared buffer either way, which is black
      // whichever path it takes. Blanking those instead would be a stream that runs at full rate and
      // is black forever with nothing in any log, which is what this did for one hour today.
      if (frame.metadata.format == platf::frame_format_e::unknown &&
          range == pyrowave_encode::dynamic_range_e::hdr10) {
        // PYROWORK01 BEGIN
        const auto max_frame_bytes = this->max_frame_bytes;
        auto work = work_observations.begin_work(pyrowave_work::kind_e::blank_hdr, max_frame_bytes);
        // PYROWORK01 END
        if (!session->encode_blank(max_frame_bytes)) {
          // PYROWORK01 BEGIN
          work_observations.discard_buffer();
          // PYROWORK01 END
          return -1;
        }
        converted_since_last_packet = true;
        // PYROWORK01 BEGIN
        work_observations.complete_work(std::move(work), true, session->bitstream());
        // PYROWORK01 END
        return session->bitstream().empty() ? -1 : 0;
      }

      // What this session was built to read, checked rather than assumed. Both ranges arrive at four
      // bytes a pixel, eight bit BGRA for SDR and packed ten bit for HDR, and each read as the other
      // is not a wrong colour, it is noise.
      //
      // What this catches, exactly: the portal backend is the only one that negotiates ten bit, from
      // the client's dynamic range, and it is also the only one that reports what it captured, as
      // p010 standing in for a ten bit source because the enum has no packed ten bit RGB. The wlroots,
      // KMS and cage backends report bgra8 whatever they took, so a ten bit frame from them would get
      // through. That is survivable only because none of them asks for one. If one starts, this check
      // has to move to something it actually fills in.
      //
      // The mismatch worth expecting is an HDR stream whose capture came back eight bit, which happens
      // when a display leaves HDR mid session. Refusing says so; encoding it would send SDR pixels
      // under BT.2020 PQ metadata, which is the dark, oversaturated picture people report as "HDR is
      // broken".
      const auto format = frame.metadata.format;
      const bool ten_bit_frame = format == platf::frame_format_e::p010;
      const bool wants_ten_bit = range == pyrowave_encode::dynamic_range_e::hdr10;
      // Unclaimed is still acceptable here, and only in an eight bit session: a backend that fills
      // nothing in is not contradicting anything, and four bytes a pixel of it is BGRA.
      const bool readable = ten_bit_frame == wants_ten_bit &&
                            (ten_bit_frame || format == platf::frame_format_e::bgra8 ||
                             format == platf::frame_format_e::unknown);
      // A backend that never filled the pitch in is not making a claim, so it is not contradicted.
      const bool four_bytes_a_pixel = frame.pixel_pitch == 0 || frame.pixel_pitch == 4;
      if (!readable || !four_bytes_a_pixel) {
        if (!complained_about_format) {
          complained_about_format = true;
          BOOST_LOG(error) << "PyroWave: capture is handing over "sv
                           << platf::from_frame_format(format) << " at "sv << frame.pixel_pitch
                           << " bytes a pixel, and this session reads "sv
                           << (wants_ten_bit ? "packed ten bit"sv : "eight bit BGRA"sv)
                           << "; ending the stream, because another session would read the same "sv
                           << "frames the same way"sv;
        }
        // Not this frame's fault and not fixable by trying again. What capture produces is decided
        // before the first frame and does not change while a session lasts, so a rebuilt session
        // meets the identical frame and refuses it identically.
        return convert_session_is_over;
      }

      // PYROWORK01 BEGIN
      const auto max_frame_bytes = this->max_frame_bytes;
      auto work = work_observations.begin_work(pyrowave_work::kind_e::packed, max_frame_bytes);
      // PYROWORK01 END
      if (!session->encode_packed(frame.cpu_data, frame.width, frame.height, frame.row_pitch,
                                max_frame_bytes)) {
        // PYROWORK01 BEGIN
        work_observations.discard_buffer();
        // PYROWORK01 END
        return -1;
      }
      converted_since_last_packet = true;
      // PYROWORK01 BEGIN
      work_observations.complete_work(std::move(work), true, session->bitstream());
      // PYROWORK01 END
      return session->bitstream().empty() ? -1 : 0;
    }

    /**
     * Make sure the next packet carries a new frame.
     *
     * The host repeats a frame when capture has nothing new, by calling encode again without a
     * convert in between. Every other encoder here answers that with a fresh packet, because asking
     * an encoder to encode is what produces one. This one held a buffer, so it handed back the frame
     * it had already sent, and a decoder drops a sequence number it has already decoded: the frame
     * arrived whole and was thrown away. Measured as a run of dropped frames at the start of every
     * session, while a game was still loading and capture had nothing new to give.
     *
     * Encoding the retained picture again costs about a millisecond and skips the colour conversion,
     * which is the expensive half.
     */
    bool prepare_packet() {
      if (converted_since_last_packet) {
        converted_since_last_packet = false;
        // PYROWORK01 BEGIN
        work_observations.prepare_cached_buffer(session->bitstream());
        // PYROWORK01 END
        return true;
      }
      // PYROWORK01 BEGIN
      const auto max_frame_bytes = this->max_frame_bytes;
      auto work = work_observations.begin_work(pyrowave_work::kind_e::retained, max_frame_bytes);
      // The lambda retains the old return line verbatim for metadata erasure.
      const auto run_original_work = [&] {
      // PYROWORK01 END
      return session->encode_retained(max_frame_bytes);
      // PYROWORK01 BEGIN
      };
      const bool encoded = run_original_work();
      return work_observations.complete_retained(std::move(work), encoded, session->bitstream());
      // PYROWORK01 END
    }

    // PYROWORK01 BEGIN
    pyrowave_work::receipt_value take_work_receipt(std::int64_t frame_index,
        const std::vector<std::uint8_t> &encoded_buffer,
        const std::vector<std::uint8_t> &packet_copy) noexcept {
      return work_observations.take_for_packet(frame_index, encoded_buffer, packet_copy);
    }

    // PYROWORK01 END
    void request_idr_frame() override {
      // Every frame already is one.
    }

    void request_normal_frame() override {
      // There is no other kind.
    }

    void invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      // Intra-only: nothing references anything, so a lost frame costs exactly itself.
      (void) first_frame;
      (void) last_frame;
    }

    const std::vector<uint8_t> &bitstream() const {
      return session->bitstream();
    }

    /// How the last frame with a picture in it reached the codec, for the stream stats.
    pyrowave_encode::route_e route() const {
      return session ? session->route() : pyrowave_encode::route_e::unknown;
    }

    /// Frames this session sent since the last report, and how many reached 99% of the byte budget.
    struct ceiling_counts_t {
      std::uint32_t frames = 0;
      std::uint32_t ceiling_frames = 0;
    };

    ceiling_counts_t take_ceiling_counts() {
      return std::exchange(ceiling_counts, {});
    }

    /**
     * Count one frame that is about to leave, against the budget it was encoded under.
     *
     * The codec fills a frame up to its budget and stops there, so a frame at the budget is one the
     * bitrate cut short. The stream stats keep the share of recent frames that were, which is how the
     * host knows a stream is starved rather than only logging it.
     */
    void note_sent_frame(std::size_t bytes) {
      ++ceiling_counts.frames;
      if (max_frame_bytes > 0 && bytes * 100 >= max_frame_bytes * 99) {
        ++ceiling_counts.ceiling_frames;
      }
    }

  private:
    std::unique_ptr<pyrowave_encode::session_t> session;
    // PYROWORK01 BEGIN
    // Neither trace identity nor global status/ACK creates this local lifetime.
    pyrowave_work::adapter_t work_observations;
    // PYROWORK01 END
    int framerate = 60;
    std::size_t max_frame_bytes = 0;
    bool converted_since_last_packet = false;
    ceiling_counts_t ceiling_counts;

    /// What the session was built to read, which decides what a frame has to be.
    pyrowave_encode::dynamic_range_e range = pyrowave_encode::dynamic_range_e::sdr;

    /// Said once each. A capture backend that hands over the wrong thing does it sixty times a second.
    bool complained_about_format = false;
    bool complained_about_import = false;
  };
#endif

  class nvenc_encode_session_t: public encode_session_t {
  public:
    nvenc_encode_session_t(
      std::unique_ptr<encode_device_frame_converter_t<platf::nvenc_encode_device_t>> converter,
      conversion_request_t conversion_request
    ):
        converter(std::move(converter)),
        conversion_request(conversion_request) {
    }

    ~nvenc_encode_session_t() override {
      retire_bitrate_observations();
    }

    int convert(frame_t &frame) override {
      if (!converter) {
        return -1;
      }

      return converter->convert(frame, conversion_request);
    }

    platf::nvenc_encode_device_t *device() const {
      return converter ? converter->device() : nullptr;
    }

    void request_idr_frame() override {
      force_idr = true;
      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("idr_api_request").u("encoder", trace_encoder).s("backend", "nvenc"));
    }

    void request_normal_frame() override {
      force_idr = false;
    }

    void invalidate_ref_frames(int64_t first_frame, int64_t last_frame) override {
      auto *encode_device = device();
      if (!encode_device || !encode_device->nvenc) {
        return;
      }

      const bool invalidated = encode_device->nvenc->invalidate_ref_frames(first_frame, last_frame);
      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("ref_invalidation_api_request").u("encoder", trace_encoder)
        .i("first_frame", first_frame).i("last_frame", last_frame).s("backend", "nvenc").u("api_result", invalidated));
      if (!invalidated) {
        force_idr = true;
      }
    }

    nvenc::nvenc_encoded_frame encode_frame(uint64_t frame_index) {
      auto *encode_device = device();
      if (!encode_device || !encode_device->nvenc) {
        return {};
      }

      if (vrr_trace::enabled() && trace_encoder) vrr_trace::record(vrr_trace::event_t("codec_input_flags").u("encoder", trace_encoder)
        .u("submission", trace_submission).u("force_idr", force_idr));
      auto result = encode_device->nvenc->encode_frame(frame_index, force_idr);
      force_idr = false;
      return result;
    }

    bitrate_update_e update_bitrate(int new_bitrate_kbps) override {
      return update_bitrate_observed(new_bitrate_kbps, std::nullopt);
    }

    bitrate_update_e update_bitrate_observed(int new_bitrate_kbps, std::optional<bitrate_application::origin_t> origin) {
      auto *encode_device = device();
      if (!encode_device || !encode_device->nvenc) {
        return bitrate_update_e::rejected;
      }
      return encode_device->nvenc->update_bitrate(new_bitrate_kbps, origin) ?
        bitrate_update_e::applied : bitrate_update_e::rejected;
    }

    void retire_bitrate_observations() noexcept override {
      if (auto *encode_device = device(); encode_device && encode_device->nvenc) {
        encode_device->nvenc->retire_bitrate_observations();
      }
    }

    std::weak_ptr<const bitrate_provenance::current_setting_t> current_bitrate_setting() const noexcept {
      auto *encode_device = device();
      return encode_device && encode_device->nvenc ? encode_device->nvenc->current_bitrate_setting() :
        std::weak_ptr<const bitrate_provenance::current_setting_t> {};
    }

    std::optional<bitrate_provenance::record_t> take_bitrate_observation(uint64_t output_timestamp) noexcept {
      auto *encode_device = device();
      return encode_device && encode_device->nvenc ?
        encode_device->nvenc->take_bitrate_observation(output_timestamp) : std::nullopt;
    }

    std::optional<int> accepted_bitrate_kbps() const noexcept {
      auto *encode_device = device();
      return encode_device && encode_device->nvenc ? encode_device->nvenc->accepted_bitrate_kbps() : std::nullopt;
    }

    bool supports_runtime_bitrate_update() const override {
      return true;
    }

    bool supports_in_place_bitrate_update() const override {
      return true;
    }

    /// Source-time pacing only: each submission's emitted time by frame index.
    std::optional<vrr_pacing::submission_times_t> source_submissions;

  private:
    std::unique_ptr<encode_device_frame_converter_t<platf::nvenc_encode_device_t>> converter;
    conversion_request_t conversion_request;
    bool force_idr = false;
  };

  struct sync_session_ctx_t {
    safe::signal_t *join_event;
    safe::mail_raw_t::event_t<bool> shutdown_event;
    safe::mail_raw_t::queue_t<packet_t> packets;
    safe::mail_raw_t::event_t<bool> idr_events;
    safe::mail_raw_t::event_t<hdr_info_t> hdr_events;
    safe::mail_raw_t::event_t<input::touch_port_t> touch_port_events;

    config_t config;
    int frame_nr;
    stream_packets::destination_t channel_data;
    safe::mail_t mail;
  };

  /**
   * What one consuming session publishes about its capture: its request, taken as the session
   * started, and what the display it encodes from opened.
   *
   * The display is shared. A second viewer joins one it did not open, and the video thread can open
   * it before the session registers its stats entry. So every session publishes for itself from its
   * own encode loop, and keeps trying until a write matched by its own generation lands, the way
   * record_capture_source() keeps its value only after one does.
   */
  struct capture_backend_publication_t {
    std::uint64_t session_generation = 0;
    stream_stats::capture_backend_t backend;
    bool published = false;
  };

  static capture_backend_publication_t capture_backend_publication(const config_t &config, const platf::capture_route_t &route) {
    capture_backend_publication_t publication;
    publication.session_generation = config.session_generation;
    publication.backend.preference = config.capture_request.preference;
#ifdef __linux__
    publication.backend.requested = stream_display_policy::canonical_capture_backend(config.capture_generation.capture_backend);
#else
    publication.backend.requested = config.capture_generation.capture_backend;
#endif
    publication.backend.opened = route.opened;
    publication.backend.route = route.route;
    publication.backend.mode_override_reason = config.capture_request.mode_override_reason;
    publication.backend.route_fallback_reason = route.fallback_reason;
    return publication;
  }

  // A display that says nothing about what it opened has nothing to publish, and a probe's display
  // is not what any session streams from, so neither ever writes. A publication that lands starts
  // the frame record over for the display it names: stats reads the frames as unknown until one
  // is written again, so the next accepted frame is written even when it matches the last one.
  // It starts the PyroWave route record over the same way, for a loop that keeps one: the landing
  // cleared the session's route, and a route written before it, while the publication was still
  // being refused, would otherwise never be written again.
  static void publish_capture_backend(
    capture_backend_publication_t &publication,
    std::optional<stream_stats::capture_source_t> &reported_source,
    std::string *reported_pyrowave_route = nullptr
  ) {
    if (publication.published || publication.session_generation == 0 ||
        publication.backend.opened.empty() || encoder_probe_active()) {
      return;
    }
    publication.published = stream_stats::record_capture_backend(publication.session_generation, publication.backend);
    if (publication.published) {
      reported_source.reset();
      if (reported_pyrowave_route) {
        reported_pyrowave_route->clear();
      }
    }
  }

  /**
   * One consumer's record of the source images it actually accepted: called only after the pacer
   * admitted the image and it converted, never for a repeat of the last image this consumer recorded,
   * an input-only loop or a probe. A Watch consumer records its own images, while its frozen
   * watch_or_input_only policy keeps every pacing authority false. Stats fences epoch and sequence again.
   *
   * The stream registers its stats entry after its video thread starts, so the first accepted image
   * can be refused. That one accepted observation is kept, unchanged, and retried from the loop's
   * later iterations, so a static source whose next frames are only repeats still lands it once.
   * A newer accepted image replaces it; nothing here touches pacing, conversion, encoding or packets.
   */
  struct accepted_capture_t {
    std::uint64_t epoch_id = 0;
    std::uint64_t sequence = 0;
    std::optional<platf::image_provenance_t> pending;

    /**
     * The one guard for both entry paths. Only an eligible consumer, and only a stamped image of this
     * consumer's own logical capture generation, where 0 is the ordinary desktop's valid generation:
     * a stale image of another generation never enters, by record or by retry.
     */
    static bool admissible(const config_t &config, const platf::image_provenance_t &provenance) {
      return !config.input_only && !encoder_probe_active() && config.session_generation != 0 &&
             provenance.capture_epoch_id != 0 && provenance.source_sequence != 0 &&
             provenance.capture_generation_id == config.capture_generation.generation_id;
    }

    /** Publish an accepted observation; on refusal keep it as the one pending observation. */
    bool publish(const config_t &config, const platf::image_provenance_t &provenance) {
      if (stream_stats::record_accepted_capture(config.session_generation, provenance)) {
        epoch_id = provenance.capture_epoch_id;
        sequence = provenance.source_sequence;
        pending.reset();
        return true;
      }
      pending = provenance;
      return false;
    }

    /** A newly accepted, converted source image. @return Whether it was published now. */
    bool record(const config_t &config, const platf::image_provenance_t &provenance) {
      if (!admissible(config, provenance)) return false;
      if (provenance.capture_epoch_id == epoch_id && provenance.source_sequence == sequence) return false;
      return publish(config, provenance);
    }

    /**
     * Retry the pending observation from an iteration that accepted no new image. A pending
     * observation that is no longer admissible for this consumer is dropped, never transferred.
     */
    bool retry(const config_t &config) {
      if (!pending) return false;
      if (!admissible(config, *pending)) {
        pending.reset();
        return false;
      }
      const auto observation = *pending;
      return publish(config, observation);
    }
  };

  struct sync_session_t {
    sync_session_ctx_t *ctx;
    std::unique_ptr<encode_session_t> session;
    std::optional<stream_stats::capture_source_t> reported_source;
    capture_backend_publication_t capture_backend;
    accepted_capture_t accepted_capture;
  };

  void record_capture_source(const config_t &config, const frame_t &frame,
                             std::optional<stream_stats::capture_source_t> &reported) {
    if (config.session_generation == 0 || !frame.valid()) return;
    const stream_stats::capture_source_t source {
      frame.width, frame.height, config.width, config.height,
      frame.source_metadata.transport, frame.source_metadata.residency,
      frame.source_metadata.format
    };
    // Dimensions normally stay fixed. Avoid another per-frame stats lock while
    // still publishing a renegotiated size or a changed capture path.
    if (reported == source) return;
    if (stream_stats::record_capture_source(config.session_generation, source)) reported = source;
  }

  /**
   * Publish how a PyroWave session's frames reach the codec, for the session's own generation, when
   * that changes.
   *
   * The first frame with a picture in it decides the route and a GPU path that falls back changes
   * it, so the loop reads it after every frame the session accepts and this writes only when it
   * moved. Like record_capture_source(), the value is kept only once a write for the session's own
   * generation lands, so a session that registers after its first frame is still written. An unknown
   * route is never written, because missing is unknown. A probe writes nothing, and nothing here
   * moves a network or video policy revision.
   */
  void record_pyrowave_route(const config_t &config, std::string_view route, std::string &reported) {
    if (config.session_generation == 0 || route.empty() || route == reported || encoder_probe_active()) {
      return;
    }
    if (stream_stats::record_pyrowave_route(config.session_generation, route)) {
      reported = route;
    }
  }

#ifdef POLARIS_BUILD_PYROWAVE
  /// What the encode loop records after a frame its session accepted: the route of a PyroWave
  /// session, read from the codec session it wraps, and nothing for any other encoder.
  void record_pyrowave_route(const config_t &config, const encode_session_t &session, std::string &reported) {
    if (const auto *pyrowave = dynamic_cast<const pyrowave_encode_session_t *>(&session)) {
      record_pyrowave_route(config, pyrowave_encode::route_name(pyrowave->route()), reported);
    }
  }

  /// What the encode loop reports with each stats sample: a PyroWave session's frames since the last
  /// sample, and how many of them reached the byte ceiling. Nothing for another encoder or a probe.
  void record_pyrowave_ceiling_frames(const config_t &config, encode_session_t &session) {
    auto *pyrowave = dynamic_cast<pyrowave_encode_session_t *>(&session);
    if (!pyrowave) {
      return;
    }
    const auto counts = pyrowave->take_ceiling_counts();
    if (config.session_generation == 0 || counts.frames == 0 || encoder_probe_active()) {
      return;
    }
    stream_stats::record_pyrowave_frames(config.session_generation, counts.frames, counts.ceiling_frames);
  }
#endif

  using encode_session_ctx_queue_t = safe::queue_t<sync_session_ctx_t>;
  using encode_e = platf::capture_e;

  struct capture_ctx_t {
    img_event_t images;
    config_t config;
    stream_packets::destination_t channel_data;
    safe::mail_t mail;
  };

  struct capture_thread_async_ctx_t {
    std::shared_ptr<safe::queue_t<capture_ctx_t>> capture_ctx_queue;
    std::thread capture_thread;

    safe::signal_t reinit_event;
    safe::signal_t reinit_request_event;
    const encoder_t *encoder_p;
    sync_util::sync_t<std::weak_ptr<platf::display_t>> display_wp;
  };

  struct capture_thread_sync_ctx_t {
    encode_session_ctx_queue_t encode_session_ctx_queue {30};
  };

  int start_capture_sync(capture_thread_sync_ctx_t &ctx);
  void end_capture_sync(capture_thread_sync_ctx_t &ctx);
  int start_capture_async(capture_thread_async_ctx_t &ctx);
  void end_capture_async(capture_thread_async_ctx_t &ctx);

  // Keep a reference counter to ensure the capture thread only runs when other threads have a reference to the capture thread
  auto capture_thread_async = safe::make_shared<capture_thread_async_ctx_t>(start_capture_async, end_capture_async);
  auto capture_thread_sync = safe::make_shared<capture_thread_sync_ctx_t>(start_capture_sync, end_capture_sync);

#ifdef _WIN32
  encoder_t nvenc {
    "nvenc"sv,
    std::make_unique<encoder_platform_formats_nvenc>(
      platf::mem_type_e::dxgi,
      platf::pix_fmt_e::nv12,
      platf::pix_fmt_e::p010,
      platf::pix_fmt_e::ayuv,
      platf::pix_fmt_e::yuv444p16
    ),
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {},  // Common options
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING | REF_FRAMES_INVALIDATION | YUV444_SUPPORT | ASYNC_TEARDOWN  // flags
  };
#elif !defined(__APPLE__)
  encoder_t nvenc {
    "nvenc"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
  #ifdef _WIN32
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_D3D11,
  #else
      AV_HWDEVICE_TYPE_CUDA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_CUDA,
  #endif
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
  #ifdef _WIN32
      dxgi_init_avcodec_hardware_input_buffer
  #else
      cuda_init_avcodec_hardware_input_buffer
  #endif
    ),
    {
      // Common options
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_nvenc"s,
    },
    {
      // Common options
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {
        // SDR-specific options
        {"profile"s, (int) nv::profile_hevc_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) nv::profile_hevc_e::main_10},
      },
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_nvenc"s,
    },
    {
      {
        {"delay"s, 0},
        {"forced-idr"s, 1},
        {"zerolatency"s, 1},
        {"surfaces"s, 1},
        {"cbr_padding"s, false},
        {"preset"s, &config::video.nv_legacy.preset},
        {"tune"s, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY},
        {"rc"s, NV_ENC_PARAMS_RC_CBR},
        {"coder"s, &config::video.nv_legacy.h264_coder},
        {"multipass"s, &config::video.nv_legacy.multipass},
        {"aq"s, &config::video.nv_legacy.aq},
      },
      {
        // SDR-specific options
        {"profile"s, (int) nv::profile_h264_e::high},
      },
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_nvenc"s,
    },
    PARALLEL_ENCODING
  };

  // Maps the configured Vulkan rate-control mode to FFmpeg's option value. Config
  // value 0 means auto: FFmpeg's Vulkan auto sentinel is FF_VK_RC_MODE_AUTO
  // (0xFFFFFFFF), which does not fit in an int option, so pass the named constant
  // instead; a raw zero would select the driver's default rate control. Other
  // values are VkVideoEncodeRateControlModeFlagBitsKHR and pass through as-is.
  std::string vulkan_rc_mode_option(int rc_mode) {
    return rc_mode == 0 ? std::string {"auto"} : std::to_string(rc_mode);
  }

  // Per-codec maxQualityLevels counts reported by the Vulkan driver for the probed
  // device (0 - H.264, 1 - HEVC, 2 - AV1). -1 means unknown: no live probe has run
  // yet or the query was unavailable, in which case quality levels are not clamped
  // and only level 0 is offered in the web UI. Declared here (rather than with the
  // other encoder probe state below) because the Vulkan codec option tables that
  // follow reference it during static initialization. Each count is atomic: a
  // stream session writes it when it opens its Vulkan device while holding only
  // the capture thread's shared lease, the same lease other sessions and the
  // web UI read it under.
  std::array<std::atomic<int>, 3> last_encoder_probe_vulkan_quality_levels_for_codec = {-1, -1, -1};

  std::array<int, 3> load_vulkan_quality_levels() {
    std::array<int, 3> levels;
    for (std::size_t i = 0; i < levels.size(); ++i) {
      levels[i] = last_encoder_probe_vulkan_quality_levels_for_codec[i].load(std::memory_order_relaxed);
    }
    return levels;
  }

  void store_vulkan_quality_levels(const std::array<int, 3> &levels) {
    for (std::size_t i = 0; i < levels.size(); ++i) {
      last_encoder_probe_vulkan_quality_levels_for_codec[i].store(levels[i], std::memory_order_relaxed);
    }
  }

  int vulkan_quality_max(const std::array<int, 3> &levels, bool include_av1) {
    int max_level = -1;
    for (std::size_t i = 0; i < levels.size(); ++i) {
      if (levels[i] <= 0 || (i == 2 && !include_av1)) {
        continue;
      }
      const auto level_max = levels[i] - 1;
      max_level = (max_level < 0) ? level_max : std::min(max_level, level_max);
    }
    return max_level;
  }

  int vulkan_quality_clamp(int configured, int max_quality_levels) {
    if (configured < 0) {
      BOOST_LOG(warning) << "Vulkan Video quality level ["sv << configured << "] is invalid; using level [0]"sv;
      return 0;
    }
    if (max_quality_levels <= 0 || configured < max_quality_levels) {
      return configured;
    }
    BOOST_LOG(warning)
      << "Vulkan Video quality level ["sv
      << configured
      << "] exceeds the driver's reported maximum for this codec; clamping to ["
      << (max_quality_levels - 1)
      << ']';
    return max_quality_levels - 1;
  }

#ifdef POLARIS_BUILD_VULKAN
  // Shared by every Vulkan codec table below so the option set lives in one place.
  const std::vector<encoder_t::option_t> vulkan_common_options {
    {"idr_interval"s, std::numeric_limits<int>::max()},
    {"tune"s, &config::video.vk.tune},
    {"rc_mode"s, [](const config_t &) { return vulkan_rc_mode_option(config::video.vk.rc_mode); }},
    {"units"s, 0},
    {"usage"s, "stream"s},
    {"content"s, "rendered"s},
    {"async_depth"s, 1},
  };

  // The configured quality level is clamped per codec to the driver-reported
  // maximum (see vulkan_quality_clamp), so each codec table carries its own copy
  // of the shared options plus that codec's clamp.
  const auto vulkan_options_for_codec = [](int codec_index) {
    std::vector<encoder_t::option_t> options(vulkan_common_options);
    options.push_back({"quality"s, [codec_index]() { return vulkan_quality_clamp(config::video.vk.quality, last_encoder_probe_vulkan_quality_levels_for_codec[codec_index].load(std::memory_order_relaxed)); }});
    return options;
  };

  const std::vector<encoder_t::option_t> vulkan_h264_options = vulkan_options_for_codec(0);
  const std::vector<encoder_t::option_t> vulkan_hevc_options = vulkan_options_for_codec(1);
  const std::vector<encoder_t::option_t> vulkan_av1_options = vulkan_options_for_codec(2);

  encoder_t vulkan {
    "vulkan"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VULKAN,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VULKAN,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      vulkan_init_avcodec_hardware_input_buffer
    ),
    { vulkan_av1_options, {}, {}, {}, {}, {}, "av1_vulkan"s },
    { vulkan_hevc_options, {}, {}, {}, {}, {}, "hevc_vulkan"s },
    { vulkan_h264_options, {}, {}, {}, {}, {}, "h264_vulkan"s },
    // The bundled FFmpeg 8.1.2 AV1 Vulkan path violates Vulkan AV1 encode
    // valid usage under both CBR and VBR on RADV: it asks for two active
    // references where the session allows one (08216), sets constantQIndex
    // outside CQP (10320), passes segmentation RADV does not support (10350),
    // names a primary reference with no slot (10291) and binds reference slots
    // no reference name points to (10335). H.264 and HEVC report none of
    // these. Keep AV1 fail-closed until FFmpeg is fixed and revalidated.
    LIMITED_GOP_SIZE | PARALLEL_ENCODING | NO_AV1
  };
#endif
  #endif

#ifdef _WIN32
  encoder_t quicksync {
    "quicksync"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_QSV,
      AV_PIX_FMT_QSV,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_VUYX,
      AV_PIX_FMT_XV30,
      dxgi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::main},
      },
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::high},
      },
      {
        // YUV444 HDR-specific options
        {"profile"s, (int) qsv::profile_av1_e::high},
      },
      {},  // Fallback options
      "av1_qsv"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
        {"recovery_point_sei"s, 0},
        {"pic_timing_sei"s, 0},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::main},
      },
      {
        // HDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::main_10},
      },
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::rext},
      },
      {
        // YUV444 HDR-specific options
        {"profile"s, (int) qsv::profile_hevc_e::rext},
      },
      {
        // Fallback options
        {"low_power"s, []() {
           return config::video.qsv.qsv_slow_hevc ? 0 : 1;
         }},
      },
      "hevc_qsv"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.qsv.qsv_preset},
        {"cavlc"s, &config::video.qsv.qsv_cavlc},
        {"forced_idr"s, 1},
        {"async_depth"s, 1},
        {"low_delay_brc"s, 1},
        {"low_power"s, 1},
        {"recovery_point_sei"s, 0},
        {"vcm"s, 1},
        {"pic_timing_sei"s, 0},
        {"max_dec_frame_buffering"s, 1},
      },
      {
        // SDR-specific options
        {"profile"s, (int) qsv::profile_h264_e::high},
      },
      {},  // HDR-specific options
      {
        // YUV444 SDR-specific options
        {"profile"s, (int) qsv::profile_h264_e::high_444p},
      },
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"low_power"s, 0},  // Some old/low-end Intel GPUs don't support low power encoding
      },
      "h264_qsv"s,
    },
    PARALLEL_ENCODING | CBR_WITH_VBR | RELAXED_COMPLIANCE | NO_RC_BUF_LIMIT | YUV444_SUPPORT
  };

  encoder_t amdvce {
    "amdvce"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_D3D11VA,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_D3D11,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      dxgi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, "lowest_latency"s},
        {"async_depth"s, 1},
        {"skip_frame"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_av1},
        {"rc"s, &config::video.amd.amd_rc_av1},
        {"usage"s, &config::video.amd.amd_usage_av1},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_amf"s,
    },
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, 1},
        {"async_depth"s, 1},
        {"skip_frame"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"gops_per_idr"s, 1},
        {"header_insertion_mode"s, "idr"s},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_hevc},
        {"rc"s, &config::video.amd.amd_rc_hevc},
        {"usage"s, &config::video.amd.amd_usage_hevc},
        {"vbaq"s, &config::video.amd.amd_vbaq},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
        {"level"s, [](const config_t &cfg) {
           auto size = cfg.width * cfg.height;
           // For 4K and below, try to use level 5.1 or 5.2 if possible
           if (size <= 8912896) {
             if (size * cfg.framerate <= 534773760) {
               return "5.1"s;
             } else if (size * cfg.framerate <= 1069547520) {
               return "5.2"s;
             }
           }
           return "auto"s;
         }},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_amf"s,
    },
    {
      // Common options
      {
        {"filler_data"s, false},
        {"forced_idr"s, 1},
        {"latency"s, 1},
        {"async_depth"s, 1},
        {"frame_skipping"s, 0},
        {"log_to_dbg"s, []() {
           return config::sunshine.min_log_level < 2 ? 1 : 0;
         }},
        {"preencode"s, &config::video.amd.amd_preanalysis},
        {"quality"s, &config::video.amd.amd_quality_h264},
        {"rc"s, &config::video.amd.amd_rc_h264},
        {"usage"s, &config::video.amd.amd_usage_h264},
        {"vbaq"s, &config::video.amd.amd_vbaq},
        {"coder"s, &config::video.amd.amd_coder},
        {"enforce_hrd"s, &config::video.amd.amd_enforce_hrd},
      },
      {
        // SDR-specific options
        {"profile"s, [](const config_t &cfg) {
           if (cfg.profile == 66) return "baseline"s;
           if (cfg.profile == 77) return "main"s;
           return "high"s;
         }},
      },
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"usage"s, 2 /* AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY */},  // Workaround for https://github.com/GPUOpen-LibrariesAndSDKs/AMF/issues/410
      },
      "h264_amf"s,
    },
    PARALLEL_ENCODING
  };
#endif

  encoder_t software {
    "software"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_NONE,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_YUV420P,
      AV_PIX_FMT_YUV420P10,
      AV_PIX_FMT_YUV444P,
      AV_PIX_FMT_YUV444P10,
      nullptr
    ),
    {
      // libsvtav1 takes different presets than libx264/libx265.
      // We set an infinite GOP length, use a low delay prediction structure,
      // force I frames to be key frames, and set max bitrate to default to work
      // around a FFmpeg bug with CBR mode.
      {
        {"svtav1-params"s, "keyint=-1:pred-struct=1:force-key-frames=1:mbr=0"s},
        {"preset"s, &config::video.sw.svtav1_preset},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options

#ifdef ENABLE_BROKEN_AV1_ENCODER
           // Due to bugs preventing on-demand IDR frames from working and very poor
           // real-time encoding performance, we do not enable libsvtav1 by default.
           // It is only suitable for testing AV1 until the IDR frame issue is fixed.
      "libsvtav1"s,
#else
      {},
#endif
    },
    {
      // x265's Info SEI is so long that it causes the IDR picture data to be
      // kicked to the 2nd packet in the frame, breaking Moonlight's parsing logic.
      // It also looks like gop_size isn't passed on to x265, so we have to set
      // 'keyint=-1' in the parameters ourselves.
      {
        {"forced-idr"s, 1},
        {"x265-params"s, "info=0:keyint=-1"s},
        {"preset"s, &config::video.sw.sw_preset},
        {"tune"s, &config::video.sw.sw_tune},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx265"s,
    },
    {
      // Common options
      {
        {"preset"s, &config::video.sw.sw_preset},
        {"tune"s, &config::video.sw.sw_tune},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "libx264"s,
    },
    H264_ONLY | PARALLEL_ENCODING | ALWAYS_REPROBE | YUV444_SUPPORT
  };

#ifdef __linux__
  encoder_t vaapi {
    "vaapi"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VAAPI,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VAAPI,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      vaapi_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_vaapi"s,
    },
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"sei"s, 0},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_vaapi"s,
    },
    {
      // Common options
      {
        {"async_depth"s, 1},
        {"sei"s, 0},
        {"idr_interval"s, std::numeric_limits<int>::max()},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "h264_vaapi"s,
    },
    PARALLEL_ENCODING
  };
#endif

#ifdef __APPLE__
  encoder_t videotoolbox {
    "videotoolbox"sv,
    std::make_unique<encoder_platform_formats_avcodec>(
      AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
      AV_HWDEVICE_TYPE_NONE,
      AV_PIX_FMT_VIDEOTOOLBOX,
      AV_PIX_FMT_NV12,
      AV_PIX_FMT_P010,
      AV_PIX_FMT_NONE,
      AV_PIX_FMT_NONE,
      vt_init_avcodec_hardware_input_buffer
    ),
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "av1_videotoolbox"s,
    },
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {},  // Fallback options
      "hevc_videotoolbox"s,
    },
    {
      // Common options
      {
        {"allow_sw"s, &config::video.vt.vt_allow_sw},
        {"require_sw"s, &config::video.vt.vt_require_sw},
        {"realtime"s, &config::video.vt.vt_realtime},
        {"prio_speed"s, 1},
        {"max_ref_frames"s, 1},
      },
      {},  // SDR-specific options
      {},  // HDR-specific options
      {},  // YUV444 SDR-specific options
      {},  // YUV444 HDR-specific options
      {
        // Fallback options
        {"flags"s, "-low_delay"},
      },
      "h264_videotoolbox"s,
    },
    DEFAULT
  };
#endif

  static encoder_t *chosen_encoder;

#ifdef POLARIS_BUILD_PYROWAVE
  /**
   * @brief PyroWave, which is not one of the probed encoders and never will be.
   *
   * Kept out of the list below on purpose. probe_encoders picks one encoder for the whole host by
   * asking FFmpeg for H.264, HEVC and AV1 by name; this codec has no FFmpeg name and is chosen per
   * session by the client, so it answers a different question and would only corrupt that one.
   *
   * All three codec slots hold the same thing. They exist because encoder_t has three, and their
   * names are read only by make_avcodec_encode_session, which this path never reaches.
   */
  encoder_t pyrowave {
    "pyrowave"sv,
    std::make_unique<encoder_platform_formats_pyrowave>(),
    {{}, {}, {}, {}, {}, {}, "pyrowave"s},
    {{}, {}, {}, {}, {}, {}, "pyrowave"s},
    {{}, {}, {}, {}, {}, {}, "pyrowave"s},
    PARALLEL_ENCODING  // A per session codec needs a per session encode thread, which is what this asks for.
  };
#endif

  /**
   * @brief The encoder this session runs on.
   *
   * Almost always the one the probe picked. A session that negotiated the compute codec is the
   * exception, and it is an exception rather than a second probed candidate because the choice is
   * the client's and lasts one session, while chosen_encoder is the host's and lasts until the next
   * probe.
   */
  const encoder_t &encoder_for_session(const config_t &config) {
#ifdef POLARIS_BUILD_PYROWAVE
    if (config.videoFormat == VIDEO_FORMAT_PYROWAVE) {
      return pyrowave;
    }
#endif
    return *chosen_encoder;
  }

  static const std::vector<encoder_t *> encoders {
#ifndef __APPLE__
    &nvenc,
#endif
#ifdef _WIN32
    &quicksync,
    &amdvce,
#endif
#ifdef __linux__
#ifdef POLARIS_BUILD_VULKAN
    &vulkan,
#endif
    &vaapi,
#endif
#ifdef __APPLE__
    &videotoolbox,
#endif
    &software
  };


  static encoder_selection_info_t encoder_selection_info;
  static std::shared_timed_mutex encoder_state_mutex;
  static thread_local bool encoder_probe_in_progress = false;

  static void invalidate_live_probe_reuse() {
    // Expected capability/fallback failures occur inside a full probe. Its
    // token is already retired and must continue to span any external reset.
    if (!encoder_probe_in_progress) successful_probe.invalidate();
  }


  static void reset_encoder_probe_state_unlocked(bool invalidate_reuse = true);

  bool encoder_probe_active() {
    return encoder_probe_in_progress;
  }

  int active_hevc_mode;
  int active_av1_mode;
  bool last_encoder_probe_supported_ref_frames_invalidation = false;
  std::array<bool, 3> last_encoder_probe_supported_yuv444_for_codec = {
    false,
    false,
    false
  };
  bool capture_fallback_allowed(std::string_view requested_display_name) {
    return requested_display_name.empty();
  }

  bool display_switch_allowed_for_exact_capture(std::string_view exact_display_name) {
    return exact_display_name.empty();
  }

  bool capture_generations_match(
    const capture_generation::identity_t &active,
    const capture_generation::identity_t &incoming
  ) {
    return active == incoming;
  }

#ifdef __linux__
  /**
   * What a session measures its generation's capture request against: polaris.conf's capture as
   * loaded, and the rule that set it aside for this request, asked with the generation's own mode,
   * compositor and exact output.
   */
  static capture_generation::request_context_t capture_request_for_session(const capture_generation::identity_t &generation) {
    capture_generation::request_context_t request;
    request.preference = stream_display_policy::loaded_capture_setting();
    request.mode_override_reason = stream_display_policy::capture_request_override_reason(
      request.preference,
      generation.capture_backend,
      generation.stream_mode,
      generation.use_cage_compositor,
      !generation.exact_display_name.empty()
    );
    return request;
  }
#endif

  capture_generation::identity_t current_capture_generation_identity() {
    auto configured_output_name = config::video.output_name;
#ifdef __linux__
    if (configured_output_name.empty()) {
      configured_output_name = config::video.linux_display.streaming_output;
    }
#endif
    capture_generation::identity_t generation {
      .requested_output_name = configured_output_name,
#ifdef __linux__
      .capture_backend = stream_display_policy::capture_for_current_mode(),
#else
      .capture_backend = config::video.capture,
#endif
      .adapter_name = config::video.adapter_name,
    };
#ifdef __linux__
    generation.stream_mode = config::video.linux_display.stream_mode;
    generation.private_runtime = config::video.linux_display.private_runtime;
    generation.headless_mode = config::video.linux_display.headless_mode;
    generation.use_cage_compositor = config::video.linux_display.use_cage_compositor;
#endif
    return generation;
  }

  std::optional<int> find_display_index(
    const std::vector<std::string> &display_names,
    std::string_view requested_display_name
  ) {
    if (requested_display_name.empty()) {
      return std::nullopt;
    }

    std::size_t requested_index = 0;
    const auto *begin = requested_display_name.data();
    const auto *end = begin + requested_display_name.size();
    const auto parsed = std::from_chars(begin, end, requested_index);
    if (parsed.ec == std::errc {} && parsed.ptr == end) {
      return requested_index < display_names.size() ?
               std::optional<int> {static_cast<int>(requested_index)} :
               std::nullopt;
    }

    for (int index = 0; index < display_names.size(); ++index) {
      if (display_names[index] == requested_display_name) {
        return index;
      }
    }
#ifdef __linux__
    return platf::kms_selection::find_alias(display_names, requested_display_name);
#else
    return std::nullopt;
#endif
  }

  void end_stream_encoder_cannot_serve(const safe::mail_t &mail);

  struct capture_failure_owner_t {
    safe::mail_t mail;
    stream_packets::destination_t destination;
    std::function<bool()> current = {};
  };

  bool capture_owner_live(const capture_failure_owner_t &owner) {
    if (!owner.mail || (owner.current && !owner.current()) || owner.mail->event<bool>(mail::shutdown)->peek()) return false;
    // Browser capture intentionally has no packet owner. Keep its ordinary behavior; absence of
    // an owner can never authorize the terminal failure below.
    if (owner.destination.capture_owner_tag() && !owner.destination.acquire()) return false;
#ifdef __linux__
    if (session_media::teardown_in_progress() || session_media::pending_start_cancelled(owner.destination.capture_owner_tag())) return false;
#endif
    return true;
  }

  bool consume_capture_failure(const platf::capture_failure_t &failure, const config_t &config,
                                const capture_failure_owner_t &owner) {
    if (failure.reason != platf::capture_failure_e::unsupported_hdr_producer_format ||
        config.dynamicRange <= 0 || config.capture_generation.stream_mode != "gamescope_stream" ||
        config.capture_generation.generation_id == 0 || failure.generation != config.capture_generation ||
        !failure.owner || failure.owner != owner.destination.capture_owner_tag() || !capture_owner_live(owner)) return false;
    // This is the actual session's separately retained mail. The opaque owner tag is never cast.
    auto delivery = owner.destination.acquire();
    if (!delivery || owner.mail->event<bool>(mail::shutdown)->peek()) return false;
    BOOST_LOG(error) << "HDR Gamescope Stream format negotiation failed: the current producer snapshot did not advertise a supported packed 10-bit RGB format for this attempt. Ending this stream; start a new stream with HDR off, or use a source providing the required HDR capture format."sv;
    end_stream_encoder_cannot_serve(owner.mail);
    return true;
  }

  using display_open_t = std::function<std::shared_ptr<platf::display_t>(platf::mem_type_e, const std::string &, const config_t &, platf::capture_failure_t &)>;
#ifdef POLARIS_TESTS
  const display_open_t *display_open_test_hook = nullptr;
  const std::function<void()> *capture_terminal_test_hook = nullptr;
#endif

  // A consumed refusal ends only this owner: @p owner_ended tells a shared worker to retire it and
  // keep serving the rest.
  platf::capture_e capture_owned_display(const std::shared_ptr<platf::display_t> &disp,
                                         const platf::display_t::push_captured_image_cb_t &push,
                                         const platf::display_t::pull_free_image_cb_t &pull, bool *cursor,
                                         const config_t &config, const capture_failure_owner_t &owner,
                                         bool *owner_ended = nullptr) {
#ifdef __linux__
    session_media::pending_start_owner_scope_t owner_scope {owner.destination.capture_owner_tag()};
#endif
    const auto result = disp->capture(push, pull, cursor);
    if (const auto failure = disp->capture_failure(); failure.reason != platf::capture_failure_e::none) {
      if (consume_capture_failure(failure, config, owner)) {
        if (owner_ended) *owner_ended = true;
        return platf::capture_e::error;
      }
    }
    return result;
  }

  // True means this owning capture path must stop, including an owner whose cancellation won.
  // Probes pass no owner and retain the ordinary pointer-only failure/retry behavior.
  bool open_capture_display(std::shared_ptr<platf::display_t> &disp, platf::mem_type_e type,
                             const std::string &name, const config_t &config, const capture_failure_owner_t *owner) {
    if (owner && !capture_owner_live(*owner)) return true;
    platf::capture_failure_t failure;
#ifdef POLARIS_TESTS
    if (display_open_test_hook) disp = (*display_open_test_hook)(type, name, config, failure);
    else
#endif
    {
#ifdef __linux__
      disp = platf::display(type, name, config, failure);
#else
      disp = platf::display(type, name, config);
#endif
    }
    if (owner && failure.reason != platf::capture_failure_e::none) {
      if (consume_capture_failure(failure, config, *owner)) return true;
    }
    return owner && !capture_owner_live(*owner);
  }

  bool reset_display(std::shared_ptr<platf::display_t> &disp, const platf::mem_type_e &type, const std::string &display_name,
                       const config_t &config, const capture_failure_owner_t *owner = nullptr) {
    constexpr int max_attempts = 3;

    for (int x = 0; x < max_attempts; ++x) {
      disp.reset();
      if (open_capture_display(disp, type, display_name, config, owner)) return true;
      if (disp) {
        break;
      }

      if (x + 1 >= max_attempts) {
        break;
      }

      std::this_thread::sleep_for(reset_display_retry_delay(x));
    }
    return false;
  }

  /**
   * @brief Update the list of display names before or during a stream.
   * @details This will attempt to keep `current_display_index` pointing at the same display.
   * @param dev_type The encoder device type used for display lookup.
   * @param display_names The list of display names to repopulate.
   * @param current_display_index The current display index or -1 if not yet known.
   * @return true when the current/preferred identity remains selectable.
   */
#ifdef POLARIS_TESTS
  thread_local const std::vector<std::string> *display_enumeration_override {};
#endif

  bool refresh_displays(
    platf::mem_type_e dev_type,
    std::vector<std::string> &display_names,
    int &current_display_index,
    std::string &preferred_display_name,
    const config_t *capture_config
  ) {
    // It is possible that the output name may be empty even if it wasn't before (device disconnected) or vice-versa
    const auto output_name = capture_config != nullptr ?
      capture_config->capture_generation.requested_output_name :
      display_device::map_output_name(config::video.output_name);
    std::string current_display_name = preferred_display_name;

    // If we have a current display index, let's start with that
    if (current_display_name.empty() && current_display_index >= 0 && current_display_index < display_names.size()) {
      current_display_name = display_names.at(current_display_index);
    }

    // Refresh the display names
    auto old_display_names = std::move(display_names);
#ifdef POLARIS_TESTS
    if (display_enumeration_override) {
      display_names = *display_enumeration_override;
    } else
#endif
    {
#ifdef __linux__
    display_names = capture_config != nullptr ?
      platf::display_names(dev_type, *capture_config) :
      platf::display_names(dev_type);
#else
    display_names = platf::display_names(dev_type);
#endif
    }

    // If we now have no displays, let's put the old display array back and fail
    if (display_names.empty() && !old_display_names.empty()) {
      BOOST_LOG(error) << "No displays were found after reenumeration!"sv;
      display_names = std::move(old_display_names);
      current_display_index = -1;
      return false;
    } else if (display_names.empty()) {
      display_names.emplace_back(output_name);
    }

    // We now have a new display name list, so reset the index back to 0
    current_display_index = 0;

    if (current_display_name.empty()) {
      current_display_name = output_name;
    }

    // Exact prior identity is authoritative. A miss cannot become display 0.
    if (!current_display_name.empty()) {
      if (const auto index = find_display_index(display_names, current_display_name)) {
        current_display_index = *index;
        return true;
      }

      current_display_index = -1;
      BOOST_LOG(error) << "Previous active display ["sv << current_display_name
                       << "] is no longer present; refusing another output"sv;
      return false;
    }

    if (const auto index = find_display_index(display_names, output_name)) {
      current_display_index = *index;
    }
    return !display_names.empty();
  }

  void refresh_displays(
    platf::mem_type_e dev_type,
    std::vector<std::string> &display_names,
    int &current_display_index,
    const config_t *capture_config = nullptr
  ) {
    static std::string empty_str = "";
    if (!refresh_displays(dev_type, display_names, current_display_index, empty_str, capture_config)) {
      current_display_index = -1;
    }
  }

  bool wait_for_capture_display_release(
    const std::shared_ptr<platf::display_t> &display,
    const std::function<bool()> &running,
    const std::function<void()> &drain_images
  ) {
    while (display.use_count() != 1) {
      if (!running()) return false;
      drain_images();
      std::this_thread::sleep_for(20ms);
    }
    return running();
  }

  /**
   * @brief The device type to open the capture display with, for the session it is being opened for.
   *
   * This thread is bound to the host's chosen encoder when it starts, which is before any client has
   * said what it wants to decode. That is right for everything the encoder decides, and wrong for
   * this one thing: the device type is what the capture backends read to decide what to offer, and a
   * codec chosen per session wants a different answer. The compute codec owns a Vulkan device that
   * imports a dmabuf; the probed encoder does not, and asking on its behalf gets a frame copied
   * through host memory for no reason.
   *
   * The front context decides, which is the convention this thread already follows for the display
   * name and the config. For every other codec it returns exactly what the binding would have.
   *
   * The synchronous capture thread reads the bound encoder directly and is right to: the choice
   * between the two threads is made by encoder_for_session as well, so a session on this codec is
   * always on the parallel one and the synchronous thread never sees it.
   */
  platf::mem_type_e capture_device_type(const encoder_t &bound, const config_t &config) {
#ifdef POLARIS_BUILD_PYROWAVE
    if (config.videoFormat == VIDEO_FORMAT_PYROWAVE && pyrowave.platform_formats) {
      return pyrowave.platform_formats->dev_type;
    }
#endif
    // The encoder this thread was handed, and not the host's current choice. They are the same
    // encoder for every session that is not the one above, and they are not the same pointer: a
    // reprobe sets the host's choice to null for as long as it runs, and it can run while this
    // thread is alive, from an HTTP handler or from another launch, with no lock between them.
    // Reading it here would be a null dereference in the capture thread on a good day and a session
    // quietly reopened on the wrong device type on a bad one.
    return bound.platform_formats->dev_type;
  }

  /**
   * The allocator state after issuing current. The largest value is issued once and then the state
   * becomes 0, which never issues again: identities are never reused, even after exhaustion.
   */
  static constexpr std::uint64_t capture_identity_after(std::uint64_t current) {
    return current == std::numeric_limits<std::uint64_t>::max() ? 0 : current + 1;
  }

  /** Take one nonzero identity from a shared allocator, or 0 permanently once it is exhausted. */
  static std::uint64_t allocate_capture_identity(std::atomic<std::uint64_t> &next) {
    auto current = next.load(std::memory_order_relaxed);
    while (current != 0) {
      if (next.compare_exchange_weak(current, capture_identity_after(current), std::memory_order_relaxed)) {
        return current;
      }
    }
    return 0;
  }

  /**
   * One producer's capture epoch: minted after each successful display open or reopen, so frames of
   * successive displays never share an identity. A probe's display mints none and its images stay
   * unstamped. Diagnostic only: nothing here changes how frames are stamped, paced or encoded.
   */
  struct trace_epoch_retirement_t {
    std::uint64_t epoch = 0;
    std::int64_t lease_pid = 0;
    ~trace_epoch_retirement_t() {
      vrr_trace::record(vrr_trace::event_t("epoch_retire_begin").u("epoch", epoch).i("lease_pid", lease_pid)
        .s("seam", "retirement_tracker_release").s("authority_withdraw_order", "unavailable_at_this_seam"));
    }
  };

  static void trace_image_fields(vrr_trace::event_t &e, const platf::image_provenance_t &p) {
    e.u("capture_generation", p.capture_generation_id).u("epoch", p.capture_epoch_id).u("source_sequence", p.source_sequence)
      .i("route_pacing", static_cast<int>(p.route.pacing)).i("route_presentation", static_cast<int>(p.route.presentation))
      .o("ready_steady_ns", vrr_trace::ns(p.ready_at)).o("raw_source_mono_ns", p.presentation.ns)
      .i("presentation_status", static_cast<int>(p.presentation.status)).u("presentation_baseline", p.presentation.baseline)
      .u("prefetched_init", p.prefetched_init).s("receipt", vrr_clock::name(p.source_time.result))
      .u("receipt_baseline", p.source_time.presentation_baseline).o("mapped_source_steady_ns", p.source_time.source_steady_ns)
      .u("mapping_uncertainty_ns", p.source_time.uncertainty_ns).i("receipt_observed_steady_ns", p.source_time.observed_steady_ns);
    e.s("raw_protocol_sec_nsec", "unavailable_from_existing_provenance");
  }

  static void start_vrr_trace() noexcept {
    vrr_trace::start_from_environment();
    static std::atomic<bool> refusal_reported {false};
    if (vrr_trace::status() == vrr_trace::status_e::refused && !refusal_reported.exchange(true)) {
      try {
        BOOST_LOG(warning) << "Private VRR trace v2 refused local collection (errno=" << vrr_trace::refusal_errno() << ")";
      } catch (...) { /* A diagnostics refusal cannot change stream control flow. */ }
    }
  }

  struct capture_epoch_t {
    std::uint64_t capture_generation_id = 0;
    std::uint64_t epoch_id = 0;
    /// Next source sequence to issue; 0 once exhausted, after which no image is stamped again.
    std::uint64_t next_sequence = 1;
    platf::capture_timing_route_t route;
    /// Historical evidence from the open; stable for the epoch's whole life.
    std::shared_ptr<const vrr_clock::proof_t> proof;
    /**
     * The display's lease, snapshotted once at open and the very object the proof was collected
     * against. Only the epoch retains it: no proof, image, receipt or statistic does.
     */
    std::shared_ptr<const vrr_clock::compositor_lease_t> lease;
    /// Clocks for the per-frame bracket; set only where a presentation clock can be mapped.
    vrr_clock::system_t *clocks = nullptr;
    std::unique_ptr<vrr_trace::clock_system_t> trace_clocks;
    vrr_clock::epoch_source_state_t source_state;
    /**
     * This epoch's live authority (its exact lease and proof), published for encode threads to check
     * at use. Withdrawn, and closed, when this epoch is replaced by a reopen or destroyed; frames and
     * their provenance never hold it.
     */
    vrr_clock::authority_publication_t authority;
    std::unique_ptr<trace_epoch_retirement_t> trace_retirement;

    /**
     * Stamp a new source frame's producer identity before any consumer can see the image. An
     * exhausted epoch or sequence leaves the image unstamped, so it can never be recorded.
     */
    void stamp(platf::img_t &img) {
      if (epoch_id == 0 || next_sequence == 0) return;
      const auto sequence = next_sequence;
      next_sequence = capture_identity_after(sequence);
      img.provenance.capture_generation_id = capture_generation_id;
      img.provenance.capture_epoch_id = epoch_id;
      img.provenance.source_sequence = sequence;
      img.provenance.route = route;
      img.provenance.clock_proof = proof;
      if (trace_clocks) trace_clocks->sequence = sequence;
      img.provenance.source_time = map_source_time(img.provenance);
      if (vrr_trace::enabled()) {
        auto e = vrr_trace::event_t("source_image");
        trace_image_fields(e, img.provenance);
        e.i("width", img.width).i("height", img.height).o("image_frame_timestamp_ns", vrr_trace::ns(img.frame_timestamp))
          .i("transport", static_cast<int>(img.frame_metadata.transport)).i("residency", static_cast<int>(img.frame_metadata.residency))
          .i("format", static_cast<int>(img.frame_metadata.format)).i("ram_pixel_layout", static_cast<int>(img.frame_metadata.ram_pixel_layout))
          .i("native_device_type", static_cast<int>(img.native_device_type));
        vrr_trace::record(e);
      }
    }

    /**
     * The per-frame receipt, observed now: the epoch's lease must be current at this moment and a
     * fresh clock read must agree with the epoch's mapping. Diagnostic only; frame_timestamp, pacing
     * and encoding never read it.
     */
    vrr_clock::source_time_receipt_t map_source_time(const platf::image_provenance_t &provenance) {
      const bool clock = route.presentation == platf::presentation_clock_e::ext_image_copy_monotonic;
      if (!clock || !clocks) {
        vrr_clock::source_time_receipt_t receipt;
        receipt.result = vrr_clock::source_time_e::no_presentation_clock;
        receipt.presentation_baseline = provenance.presentation.baseline;
        return receipt;
      }
      const vrr_clock::source_time_input_t input {
        .route_has_presentation_clock = true,
        .capture_epoch_id = epoch_id,
        .status = provenance.presentation.status,
        .presentation_ns = provenance.presentation.ns,
        .presentation_baseline = provenance.presentation.baseline,
        .prefetched_init = provenance.prefetched_init,
        .ready_at = provenance.ready_at,
      };
      return vrr_clock::map_source_time(input, proof.get(), lease.get(), *clocks, source_state, {});
    }
  };

  static std::atomic<std::uint64_t> next_capture_epoch_id {1};

  /** What both capture threads do to a pooled image they hand to a backend again. */
  static void reset_pooled_image(platf::img_t &img) {
    img.frame_timestamp.reset();
    // Only the pool holds a pulled image, so no consumer can observe this reset.
    img.provenance = {};
  }

  /**
   * Stamp a newly captured image once, before its first raise. An image already stamped since its
   * pool reset is never written again, so a consumer holding it can never see its provenance change.
   */
  static void stamp_new_source_image(capture_epoch_t &epoch, platf::img_t *img, bool frame_captured) {
    if (frame_captured && img && img->provenance.capture_epoch_id == 0) {
      epoch.stamp(*img);
    }
  }

  /// The clocks every production epoch reads: the kernel's, on Linux; none elsewhere.
  static vrr_clock::system_t *production_epoch_clocks() {
#ifdef __linux__
    return &vrr_clock::linux_probe::real_system();
#else
    return nullptr;
#endif
  }

  /**
   * Open one epoch whose proof and per-frame mapping read clocks. Production passes the kernel's
   * (production_epoch_clocks()); only the test stepper passes another. A null clocks pointer leaves the
   * epoch without a proof, so its frames can never map.
   */
  static capture_epoch_t open_capture_epoch(const platf::display_t &disp, std::uint64_t capture_generation_id,
                                            [[maybe_unused]] vrr_clock::system_t *clocks) {
    capture_epoch_t epoch;
    if (encoder_probe_active()) return epoch;
    start_vrr_trace();
    epoch.capture_generation_id = capture_generation_id;
    epoch.epoch_id = allocate_capture_identity(next_capture_epoch_id);
    if (epoch.epoch_id == 0) return epoch;  // exhausted: unstamped, unrecordable, never a reused identity
    epoch.route = disp.capture_timing;
    if (vrr_trace::enabled()) {
      // Trace setup allocation failure must leave the original clock route in place.
      try {
        epoch.trace_retirement = std::make_unique<trace_epoch_retirement_t>();
        epoch.trace_retirement->epoch = epoch.epoch_id;
        if (clocks) {
          epoch.trace_clocks = std::make_unique<vrr_trace::clock_system_t>(*clocks, epoch.epoch_id);
          clocks = epoch.trace_clocks.get();
        }
      } catch (...) {
        vrr_trace::record(vrr_trace::event_t("instrumentation_refused").u("epoch", epoch.epoch_id).s("seam", "clock_proxy_allocation"));
      }
    }
#ifdef __linux__
    if (epoch.route.presentation == platf::presentation_clock_e::ext_image_copy_monotonic && clocks) {
      // The expectation is the lease this display retained when it connected to its frozen private
      // generation (none for desktop, KMS, Gamescope, unowned or probe displays). collect() verifies
      // the socket peer it actually reads against it, so the clock domain is verified only for that
      // still-current compositor. Diagnostic only: pacing and timestamps are unchanged.
      // Snapshot the lease once: the proof is collected against this object, and every frame of
      // the epoch is later checked against the same one, never against a newer foreign lease.
      epoch.lease = disp.compositor_lease();
      epoch.clocks = clocks;
      epoch.proof = vrr_clock::collect(
        disp.presentation_peer_fd(),
        epoch.epoch_id,
        *epoch.clocks,
        vrr_clock::mapping_limits_t {},
        epoch.lease
      );
      // Only an epoch whose own proof authorises clock comparison under its own lease has authority
      // to publish. It names the same lease and proof objects, never a later one.
      if (epoch.lease && epoch.proof && vrr_clock::authorises_clock_comparison(*epoch.proof)) {
        epoch.authority = vrr_clock::authority_publication_t {std::make_shared<vrr_clock::epoch_authority_t>(
          epoch.epoch_id, epoch.capture_generation_id, epoch.proof, epoch.lease
        )};
      }
    }
#endif
    if (vrr_trace::enabled()) {
      auto e = vrr_trace::event_t("epoch_open").u("epoch", epoch.epoch_id).u("capture_generation", capture_generation_id)
        .i("route_pacing", static_cast<int>(epoch.route.pacing)).i("route_presentation", static_cast<int>(epoch.route.presentation))
        .u("authority_published", epoch.authority.published()).u("lease_present", !!epoch.lease);
      e.s("lease_current_raw_checks", "unavailable_from_existing_API");
      if (epoch.lease) {
        e.i("lease_pid", epoch.lease->process.pid).u("lease_uid", epoch.lease->process.uid).u("lease_starttime", epoch.lease->process.starttime);
        if (epoch.trace_retirement) epoch.trace_retirement->lease_pid = epoch.lease->process.pid;
      }
      if (epoch.proof) {
        const auto &p = *epoch.proof;
        e.u("proof_epoch", p.capture_epoch_id).s("time_namespace", vrr_clock::name(p.time_namespace)).s("namespace_reason", p.namespace_reason)
          .u("producer_identity_verified", p.producer_identity_verified).s("producer_identity_reason", p.producer_identity_reason)
          .i("epoch_start_mono_ns", p.epoch_start_mono_ns).u("clock_domain_verified", p.clock_domain_verified)
          .u("mapping_valid", p.mapping.valid).s("mapping_reason", p.mapping.reason).u("mapping_samples", p.mapping.samples)
          .u("mapping_max_delta_ns", p.mapping.max_delta_ns).u("mapping_max_bracket_ns", p.mapping.max_bracket_ns)
          .u("mapping_uncertainty_ns", p.mapping.uncertainty_ns).i("steady_to_mono_offset_ns", p.mapping.steady_to_mono_offset_ns);
      } else e.n("proof_epoch");
      vrr_trace::record(e);
    }
    return epoch;
  }

  static capture_epoch_t open_capture_epoch(const platf::display_t &disp, std::uint64_t capture_generation_id) {
    return open_capture_epoch(disp, capture_generation_id, production_epoch_clocks());
  }

  void captureThread(
    std::shared_ptr<safe::queue_t<capture_ctx_t>> capture_ctx_queue,
    sync_util::sync_t<std::weak_ptr<platf::display_t>> &display_wp,
    safe::signal_t &reinit_event,
    safe::signal_t &reinit_request_event,
    const encoder_t &encoder
  ) {
    std::vector<capture_ctx_t> capture_ctxs;

    // Every display this thread opens asks this, because a session that negotiated the compute codec
    // needs a device type the bound encoder would never ask for. It is a call rather than a value
    // because the front context outlives none of this: sessions arrive and leave, and a reinit asks
    // again on behalf of whoever is at the front then.
    //
    // Six openings in here and all of them have to agree. One that reads the bound encoder instead
    // hands back a display with no dmabuf offer behind it, and the frames go back to being copied
    // through host memory for the rest of the session with nothing to say they are. That is what the
    // two on the reinit path did until this was one name.
    const auto session_device_type = [&]() {
      return capture_device_type(encoder, capture_ctxs.front().config);
    };

    auto fg = util::fail_guard([&]() {
      capture_ctx_queue->stop();

      // Stop all sessions listening to this thread
      for (auto &capture_ctx : capture_ctxs) {
        capture_ctx.images->stop();
      }
      for (auto &capture_ctx : capture_ctx_queue->unsafe()) {
        capture_ctx.images->stop();
      }
    });

    auto switch_display_event = mail::man->event<int>(mail::switch_display);

    // Wait for the initial capture context or a request to stop the queue
    auto initial_capture_ctx = capture_ctx_queue->pop();
    if (!initial_capture_ctx) {
      return;
    }
    capture_ctxs.emplace_back(std::move(*initial_capture_ctx));
    auto initial_capture_failure = util::fail_guard([] { invalidate_live_probe_reuse(); });

    std::vector<std::string> display_names;
    int display_p = -1;
    std::shared_ptr<platf::display_t> disp;
    const auto active_generation = capture_ctxs.front().config.capture_generation;
    const auto &exact_display_name = active_generation.exact_display_name;
    // The one intake rule: a context joins only the generation this thread opened.
    const auto admit_capture_ctx = [&](std::optional<capture_ctx_t> &incoming_capture_ctx) {
      if (!capture_generations_match(
            active_generation,
            incoming_capture_ctx->config.capture_generation
          )) {
        BOOST_LOG(error) << "Rejecting capture context from generation ["sv
                         << incoming_capture_ctx->config.capture_generation.exact_display_name
                         << "/"sv << incoming_capture_ctx->config.capture_generation.stream_mode
                         << "] while generation ["sv << exact_display_name
                         << "/"sv << active_generation.stream_mode << "] is active"sv;
        incoming_capture_ctx->images->stop();
        return;
      }
      capture_ctxs.emplace_back(std::move(*incoming_capture_ctx));
    };
    // An owner that must stop (cancelled, or its HDR refusal consumed) leaves exactly as the push
    // callback prunes a stopped one; the others keep this thread. With no subscriber left, wait for
    // the next one as this thread started. False only once the queue stops.
    const auto retire_front_capture_owner = [&]() {
      capture_ctxs.front().images->stop();
      capture_ctxs.erase(capture_ctxs.begin());
      while (capture_ctxs.empty()) {
        auto incoming_capture_ctx = capture_ctx_queue->pop();
        if (!incoming_capture_ctx) return false;
        admit_capture_ctx(incoming_capture_ctx);
      }
      return capture_ctx_queue->running();
    };
    while (!disp) {
#ifdef __linux__
    session_media::pending_start_owner_scope_t initial_owner_scope {
      capture_ctxs.front().channel_data.capture_owner_tag()
    };
#endif
    if (!exact_display_name.empty()) {
      const capture_failure_owner_t owner {capture_ctxs.front().mail, capture_ctxs.front().channel_data};
      if (open_capture_display(disp, session_device_type(), exact_display_name, capture_ctxs.front().config, &owner)) {
        disp.reset();
        if (!retire_front_capture_owner()) return;
        continue;
      }
    }
    if (!disp && !capture_fallback_allowed(exact_display_name)) {
      BOOST_LOG(error) << "Requested display ["sv << exact_display_name
                       << "] could not be initialized; refusing another output"sv;
      return;
    }
    if (!disp) {
      // Get all the monitor names now, rather than at boot, to
      // get the most up-to-date list available monitors
      refresh_displays(
        session_device_type(),
        display_names,
        display_p,
        &capture_ctxs.front().config
      );
      if (display_p < 0 || display_p >= display_names.size()) {
        BOOST_LOG(error) << "Requested display is unavailable for initial capture setup"sv;
        return;
      }
      const capture_failure_owner_t owner {capture_ctxs.front().mail, capture_ctxs.front().channel_data};
      if (open_capture_display(disp, session_device_type(), display_names[display_p], capture_ctxs.front().config, &owner)) {
        disp.reset();
        if (!retire_front_capture_owner()) return;
        continue;
      }
      if (disp) {
        proc::proc.display_name = display_names[display_p];
      } else {
        return;
      }
    }
    }

    display_wp = disp;
    initial_capture_failure.disable();
    auto capture_epoch = open_capture_epoch(*disp, active_generation.generation_id);

    constexpr auto capture_buffer_size = 12;
    std::list<std::shared_ptr<platf::img_t>> imgs(capture_buffer_size);

    std::vector<std::optional<std::chrono::steady_clock::time_point>> imgs_used_timestamps;
    const std::chrono::seconds trim_timeot = 3s;
    auto trim_imgs = [&]() {
      // count allocated and used within current pool
      size_t allocated_count = 0;
      size_t used_count = 0;
      for (const auto &img : imgs) {
        if (img) {
          allocated_count += 1;
          if (img.use_count() > 1) {
            used_count += 1;
          }
        }
      }

      // remember the timestamp of currently used count
      const auto now = std::chrono::steady_clock::now();
      if (imgs_used_timestamps.size() <= used_count) {
        imgs_used_timestamps.resize(used_count + 1);
      }
      imgs_used_timestamps[used_count] = now;

      // decide whether to trim allocated unused above the currently used count
      // based on last used timestamp and universal timeout
      size_t trim_target = used_count;
      for (size_t i = used_count; i < imgs_used_timestamps.size(); i++) {
        if (imgs_used_timestamps[i] && now - *imgs_used_timestamps[i] < trim_timeot) {
          trim_target = i;
        }
      }

      // trim allocated unused above the newly decided trim target
      if (allocated_count > trim_target) {
        size_t to_trim = allocated_count - trim_target;
        // prioritize trimming least recently used
        for (auto it = imgs.rbegin(); it != imgs.rend(); it++) {
          auto &img = *it;
          if (img && img.use_count() == 1) {
            img.reset();
            to_trim -= 1;
            if (to_trim == 0) {
              break;
            }
          }
        }
        // forget timestamps that no longer relevant
        imgs_used_timestamps.resize(trim_target + 1);
      }
    };

    auto pull_free_image_callback = [&](std::shared_ptr<platf::img_t> &img_out) -> bool {
      img_out.reset();
      while (capture_ctx_queue->running()) {
        // pick first allocated but unused
        for (auto it = imgs.begin(); it != imgs.end(); it++) {
          if (*it && it->use_count() == 1) {
            img_out = *it;
            if (it != imgs.begin()) {
              // move image to the front of the list to prioritize its reusal
              imgs.erase(it);
              imgs.push_front(img_out);
            }
            break;
          }
        }
        // otherwise pick first unallocated
        if (!img_out) {
          for (auto it = imgs.begin(); it != imgs.end(); it++) {
            if (!*it) {
              // allocate image
              *it = disp->alloc_img();
              img_out = *it;
              if (it != imgs.begin()) {
                // move image to the front of the list to prioritize its reusal
                imgs.erase(it);
                imgs.push_front(img_out);
              }
              break;
            }
          }
        }
        if (img_out) {
          // trim allocated but unused portion of the pool based on timeouts
          trim_imgs();
          reset_pooled_image(*img_out);
          return true;
        } else {
          // sleep and retry if image pool is full
          std::this_thread::sleep_for(1ms);
        }
      }
      return false;
    };

    // Capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::critical);

    while (capture_ctx_queue->running()) {
      bool artificial_reinit = false;

      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        stamp_new_source_image(capture_epoch, img.get(), frame_captured);
        KITTY_WHILE_LOOP(auto capture_ctx = std::begin(capture_ctxs), capture_ctx != std::end(capture_ctxs), {
          if (!capture_ctx->images->running()) {
            capture_ctx = capture_ctxs.erase(capture_ctx);

            continue;
          }

          if (frame_captured) {
            capture_ctx->images->raise(img);
          }

          ++capture_ctx;
        })

        if (!capture_ctx_queue->running()) {
          return false;
        }

        while (capture_ctx_queue->peek()) {
          auto incoming_capture_ctx = capture_ctx_queue->pop();
          if (!incoming_capture_ctx) {
            return false;
          }
          admit_capture_ctx(incoming_capture_ctx);
        }

        if (switch_display_event->peek()) {
          if (!display_switch_allowed_for_exact_capture(exact_display_name)) {
            const auto requested_display = *switch_display_event->pop();
            BOOST_LOG(warning) << "Ignoring display switch request ["sv
                               << requested_display << "] while exact display ["sv
                               << exact_display_name << "] is owned"sv;
          } else {
            BOOST_LOG(info) << "Capture: display switch requested; reinitializing display capture"sv;
            artificial_reinit = true;
            return false;
          }
        }

        if (reinit_request_event.peek()) {
          BOOST_LOG(info) << "Capture: encoder requested a rebuild of the capture path; reinitializing display capture"sv;
          artificial_reinit = true;
          return false;
        }

        return true;
      };

      const auto capture_config = capture_ctxs.front().config;
      const auto capture_owner = capture_ctxs.front().channel_data.capture_owner_tag();
      const capture_failure_owner_t owner {capture_ctxs.front().mail, capture_ctxs.front().channel_data, [&] {
        return !capture_ctxs.empty() && capture_ctxs.front().channel_data.capture_owner_tag() == capture_owner &&
               capture_ctxs.front().config.capture_generation == capture_config.capture_generation;
      }};
      bool owner_ended = false;
      auto status = capture_owned_display(disp, push_captured_image_callback, pull_free_image_callback,
                                           &display_cursor, capture_config, owner, &owner_ended);
      if (owner_ended) {
        // Reopen for the next subscriber of this generation, which may be SDR or another owner.
        if (!retire_front_capture_owner()) return;
        status = platf::capture_e::reinit;
      }

      if (artificial_reinit && status != platf::capture_e::error) {
        status = platf::capture_e::reinit;

        artificial_reinit = false;
      }

      switch (status) {
        case platf::capture_e::reinit:
          {
            invalidate_live_probe_reuse();
            reinit_event.raise(true);

            // Some classes of images contain references to the display --> display won't delete unless img is deleted
            for (auto &img : imgs) {
              img.reset();
            }

            // display_wp is modified in this thread only
            // Wait for the other shared_ptr's of display to be destroyed.
            // New displays will only be created in this thread.
            const auto released = wait_for_capture_display_release(disp, [&] {
              return capture_ctx_queue->running();
            }, [&] {
              // Free images that weren't consumed by the encoders. These can reference the display and prevent
              // the ref count from reaching 1. We do this here rather than on the encoder thread to avoid race
              // conditions where the encoding loop might free a good frame after reinitializing if we capture
              // a new frame here before the encoder has finished reinitializing.
              KITTY_WHILE_LOOP(auto capture_ctx = std::begin(capture_ctxs), capture_ctx != std::end(capture_ctxs), {
                if (!capture_ctx->images->running()) {
                  capture_ctx = capture_ctxs.erase(capture_ctx);
                  continue;
                }

                while (capture_ctx->images->try_pop()) {}

                ++capture_ctx;
              });

            });
            // Stopped packet queues can retain their display until after this
            // thread joins. Their ownership remains intact while we exit.
            if (!released) return;

            while (capture_ctx_queue->running()) {
              // Release the display before reenumerating displays, since some capture backends
              // only support a single display session per device/application.
              disp.reset();

              if (!exact_display_name.empty()) {
                if (switch_display_event->peek() &&
                    !display_switch_allowed_for_exact_capture(exact_display_name)) {
                  const auto requested_display = *switch_display_event->pop();
                  BOOST_LOG(warning) << "Ignoring display switch request ["sv
                                     << requested_display << "] while exact display ["sv
                                     << exact_display_name << "] is owned"sv;
                }
                {
#ifdef __linux__
                  session_media::pending_start_owner_scope_t owner_scope {
                    capture_ctxs.front().channel_data.capture_owner_tag()
                  };
#endif
                  const capture_failure_owner_t owner {capture_ctxs.front().mail, capture_ctxs.front().channel_data};
                  if (reset_display(
                    disp,
                    session_device_type(),
                    exact_display_name,
                    capture_ctxs.front().config,
                    &owner
                  )) {
                    if (!retire_front_capture_owner()) return;
                    continue;
                  }
                }
                if (!disp) {
                  BOOST_LOG(error) << "Exact active display ["sv << exact_display_name
                                   << "] could not be reopened; refusing another output"sv;
                  return;
                }
                break;
              }

              // Only an explicit switch or an unnamed legacy session may enumerate.
              refresh_displays(
                session_device_type(),
                display_names,
                display_p,
                &capture_ctxs.front().config
              );

              // Process any pending display switch with the new list of displays
              if (switch_display_event->peek()) {
                const auto requested_display = *switch_display_event->pop();
                if (auto clamped_display = clamp_display_index(requested_display, display_names.size())) {
                  display_p = *clamped_display;
                } else {
                  BOOST_LOG(warning) << "Ignoring display switch request ["sv
                                     << requested_display << "] because no displays are available"sv;
                }
              }

              if (display_p < 0 || display_p >= display_names.size()) {
                BOOST_LOG(error) << "Requested display is unavailable after reenumeration"sv;
                return;
              }

              // reset_display() will sleep between retries
              {
#ifdef __linux__
                session_media::pending_start_owner_scope_t owner_scope {
                  capture_ctxs.front().channel_data.capture_owner_tag()
                };
#endif
                const capture_failure_owner_t owner {capture_ctxs.front().mail, capture_ctxs.front().channel_data};
                if (reset_display(
                  disp,
                  session_device_type(),
                  display_names[display_p],
                  capture_ctxs.front().config,
                  &owner
                )) {
                  if (!retire_front_capture_owner()) return;
                  continue;
                }
              }
              if (disp) {
                proc::proc.display_name = display_names[display_p];
                break;
              }
            }
            if (!disp) {
              return;
            }

            display_wp = disp;
            capture_epoch = open_capture_epoch(*disp, active_generation.generation_id);

            reinit_request_event.reset();
            reinit_event.reset();
            continue;
          }
        case platf::capture_e::error:
          successful_probe.invalidate();
          [[fallthrough]];
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return;
        default:
          BOOST_LOG(error) << "Unrecognized capture status ["sv << (int) status << ']';
          return;
      }
    }
  }

  /// A steady time as exact nanoseconds; nullopt when the clock's ticks cannot say it exactly.
  static std::optional<std::int64_t> steady_ns_of(std::chrono::steady_clock::time_point at) {
    return vrr_clock::exact_ns(at.time_since_epoch());
  }

  /// The steady time of a pacing timestamp, which was checked representable when it was made.
  static std::chrono::steady_clock::time_point steady_at_ns(std::int64_t ns) {
    return std::chrono::steady_clock::time_point {
      std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds {ns})
    };
  }

  /// Record a source-paced submission's emitted time under its index. False when it has none.
  static bool record_source_submission(std::optional<vrr_pacing::submission_times_t> &submissions,
                                       std::int64_t index,
                                       const std::optional<std::chrono::steady_clock::time_point> &frame_timestamp,
                                       encode_session_t &session) {
    const auto ns = frame_timestamp ? steady_ns_of(*frame_timestamp) : std::nullopt;
    if (!ns) return false;
    submissions->put(index, *ns);
    if (vrr_trace::enabled() && session.trace_encoder) {
      session.trace_timing_submissions.put(index, session.trace_submission, session.trace_encoder);
      vrr_trace::record(vrr_trace::event_t("source_submission_time_put").u("encoder", session.trace_encoder).u("submission", session.trace_submission)
        .i("pts", index).i("emit_ns", *ns).u("source_time_paced", submissions->next_source_time_paced));
    }
    return true;
  }

  static vrr_trace::event_t trace_encoder_event(const char *kind, const encode_session_t &session) {
    return vrr_trace::event_t(kind).u("encoder", session.trace_encoder).u("session_generation", session.trace_session_generation)
      .u("generation_present", session.trace_generation_present).u("generation", session.trace_generation)
      .u("synchronized", session.trace_synchronized).u("surface", session.trace_surface);
  }

  static void trace_encoder_open(encode_session_t &session, const config_t &config, std::optional<std::uint64_t> generation, bool synchronized) {
    if (!vrr_trace::enabled() || config.session_generation == 0 || encoder_probe_active()) return;
    session.trace_encoder = vrr_trace::next_id();
    session.trace_session_generation = config.session_generation;
    session.trace_generation_present = generation.has_value();
    session.trace_generation = generation.value_or(0);
    session.trace_synchronized = synchronized;
    const auto rate = encoding_framerate_to_rational(config);
    auto row = trace_encoder_event("encoder_open", session).u("capture_generation", config.capture_generation.generation_id)
      .i("codec", config.videoFormat).i("dynamic_range", config.dynamicRange).i("rate_num", rate.num).i("rate_den", rate.den)
      .i("bitrate_kbps", config.bitrate)
      .s("bitrate_authority", "successful_open_config").u("vrr_eligible", config.vrr_pacing.eligible());
    if (const auto *av = dynamic_cast<const avcodec_encode_session_t *>(&session); av && av->avcodec_ctx)
      row.i("avcodec_bit_rate_bps", av->avcodec_ctx->bit_rate);
    else row.n("avcodec_bit_rate_bps");
    vrr_trace::record(row);
    vrr_trace::record_session_policy(trace_encoder_event("session_policy", session)
      .u("capture_generation", config.capture_generation.generation_id), config.trace_display_policy);
  }

  static void trace_surface(encode_session_t &session, const platf::image_provenance_t *provenance, const char *branch) {
    if (!vrr_trace::enabled()) return;
    const auto previous = session.trace_surface;
    session.trace_surface = vrr_trace::next_id();
    auto e = trace_encoder_event("surface_converted", session).u("previous_surface", previous).s("branch", branch);
    if (provenance) trace_image_fields(e, *provenance);
    else e.n("epoch").n("source_sequence");
    vrr_trace::record(e);
  }

  static void trace_packet_output(encode_session_t &session, packet_raw_t &packet, std::int64_t current_pts, bool ordered_erase) {
    if (!vrr_trace::enabled() || !session.trace_encoder) return;
    packet.trace_encoder = session.trace_encoder;
    packet.trace_packet = vrr_trace::next_id();
    const auto match = session.trace_submissions.take(packet.frame_index(), session.trace_encoder, ordered_erase);
    if (match) packet.trace_submission = match->id;
    auto e = trace_encoder_event("encoder_output", session).u("packet", packet.trace_packet).u("submission", packet.trace_submission)
      .i("output_pts", packet.frame_index()).i("current_call_pts", current_pts).u("delayed", packet.frame_index() != current_pts)
      .u("actual_idr", packet.is_idr()).u("actual_after_ref_invalidation", packet.after_ref_frame_invalidation)
      .u("bytes", packet.data_size()).s("join", match ? "pts" : "unavailable")
      .o("frame_timestamp_ns", vrr_trace::ns(packet.frame_timestamp)).o("encode_done_ns", vrr_trace::ns(packet.encode_done_timestamp))
      .u("source_clock_timestamp", packet.source_clock_timestamp).u("source_time_paced", packet.source_time_paced);
    // The output's surface comes ONLY through its submission join, not the current surface field.
    vrr_trace::record(e);
  }

  int encode_avcodec(int64_t frame_nr, avcodec_encode_session_t &session, safe::mail_raw_t::queue_t<packet_t> &packets, stream_packets::destination_t channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    auto submission = session.bitrate_observations ? session.bitrate_observations->capture_before_submit(frame_nr) :
      bitrate_application::adapter_t::submission_sink_t {};
    auto *encode_device = session.device();
    if (!encode_device || !encode_device->frame) {
      return -1;
    }

    auto &frame = encode_device->frame;
    frame->pts = frame_nr;
    // A source-paced session gives every submission an explicit time. Fail closed without one.
    if (session.source_submissions && !record_source_submission(session.source_submissions, frame_nr, frame_timestamp, session)) {
      BOOST_LOG(error) << "Source-paced frame "sv << frame_nr << " has no emitted time; refusing to encode it"sv;
      return -1;
    }

    auto &ctx = session.avcodec_ctx;

    auto &sps = session.sps;
    auto &vps = session.vps;

    // send the frame to the encoder
    if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("codec_input_flags", session)
      .u("submission", session.trace_submission).i("pict_type", frame->pict_type).i("frame_flags", frame->flags));
    auto ret = avcodec_send_frame(ctx.get(), frame);
    if (ret >= 0) submission.accepted(bitrate_application::submit_stage_e::avcodec_send_frame_success);
    if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("codec_submit_result", session)
      .u("submission", session.trace_submission).i("result", ret));
    if (ret < 0) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
      BOOST_LOG(error) << "Could not send a frame for encoding: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, ret);

      return -1;
    }

    session.frame_submitted = true;
    while (ret >= 0) {
      auto packet = std::make_unique<packet_raw_avcodec>();
      auto av_packet = packet.get()->av_packet;

      ret = avcodec_receive_packet(ctx.get(), av_packet);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return 0;
      } else if (ret < 0) {
        if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("codec_receive_error", session).i("code", ret).i("current_call_pts", frame_nr));
        return ret;
      }

      if (session.bitrate_observations) {
        const auto setting = session.bitrate_observations->take_output(
          bitrate_application::output_stage_e::avcodec_packet_pts, av_packet->pts);
        if (setting) packet->encoder_setting.emplace(*setting);
      }

      if (av_packet->flags & AV_PKT_FLAG_KEY) {
        BOOST_LOG(debug) << "Frame "sv << frame_nr << ": IDR Keyframe (AV_FRAME_FLAG_KEY)"sv;
      }

      if ((frame->flags & AV_FRAME_FLAG_KEY) && !(av_packet->flags & AV_PKT_FLAG_KEY)) {
        BOOST_LOG(error) << "Encoder did not produce IDR frame when requested!"sv;
      }

      if (session.inject) {
        if (session.inject == 1) {
          auto h264 = cbs::make_sps_h264(ctx.get(), av_packet);

          sps = std::move(h264.sps);
        } else {
          auto hevc = cbs::make_sps_hevc(ctx.get(), av_packet);

          sps = std::move(hevc.sps);
          vps = std::move(hevc.vps);

          if (vps.old.size()) {
            session.replacements->emplace_back(
              std::string_view((char *) std::begin(vps.old), vps.old.size()),
              std::string_view((char *) std::begin(vps._new), vps._new.size())
            );
          }
        }

        session.inject = 0;

        // A parameter set that could not be read has nothing to replace.
        if (sps.old.size()) {
          session.replacements->emplace_back(
            std::string_view((char *) std::begin(sps.old), sps.old.size()),
            std::string_view((char *) std::begin(sps._new), sps._new.size())
          );
        }
      }

      if (session.source_submissions) {
        // Delayed output keeps the time of the frame it encodes, never the one just submitted.
        const auto emitted = session.source_submissions->take(av_packet->pts);
        if (vrr_trace::enabled() && session.trace_encoder) {
          (void) session.trace_timing_submissions.take(av_packet->pts, session.trace_encoder, true);
          vrr_trace::record(trace_encoder_event("source_submission_time_take", session).i("pts", av_packet->pts).u("available", !!emitted));
        }
        if (!emitted) {
          trace_packet_output(session, *packet, frame_nr, true);
          if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("output_refused", session).u("packet", packet->trace_packet).s("reason", "source_submission_time_unavailable"));
          BOOST_LOG(error) << "Encoder returned frame "sv << av_packet->pts
                           << " with no recorded source-paced submission; refusing to send it"sv;
          return -1;
        }
        packet->frame_timestamp = steady_at_ns(emitted->emit_ns);
        packet->source_time_paced = emitted->source_time_paced;
        packet->source_clock_timestamp = true;
        packet->encode_done_timestamp = std::chrono::steady_clock::now();
      } else if (av_packet && av_packet->pts == frame_nr) {
        packet->frame_timestamp = frame_timestamp;
        packet->encode_done_timestamp = std::chrono::steady_clock::now();
      }

      packet->contains_captured_content = session.output_contains_capture(av_packet->pts, frame_nr);
      trace_packet_output(session, *packet, frame_nr, !!session.source_submissions);

      packet->replacements = session.replacements;
      // Hardware packet buffers may depend on thread-affine conversion
      // resources. Detach them here so teardown stays on the encoder thread.
      if (!packet->detach_encoder_buffer()) {
        if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("output_refused", session).u("packet", packet->trace_packet).s("reason", "detach_encoder_buffer_failed"));
        return AVERROR(ENOMEM);
      }
      // The detached copy is ours to shrink. On a still screen in CBR, filler
      // is nearly all of an AMD frame.
      auto *detached = packet->av_packet;
      const auto stripped_size = cbs::strip_filler_data(detached->data, static_cast<std::size_t>(detached->size), ctx->codec_id);
      if (stripped_size < static_cast<std::size_t>(detached->size)) {
        if (!session.filler_stripped) {
          BOOST_LOG(info) << "Removing the filler data the encoder pads frames with"sv;
          session.filler_stripped = true;
        }
        av_shrink_packet(detached, static_cast<int>(stripped_size));
      }
      packet->channel_data = channel_data;
      packet->trace_enqueue_attempted = packet->trace_packet != 0;
      if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("packet_enqueue", session).u("packet", packet->trace_packet));
      packets->raise(std::move(packet));
    }

    return 0;
  }

#ifdef POLARIS_BUILD_PYROWAVE
  /**
   * @brief Hand over the packets convert() produced.
   *
   * The work happened in convert(), which is the call that is given a frame. Every packet is marked
   * a keyframe because every one of them is part of one: PyroWave is intra-only, so there is no
   * delta frame for the flag to distinguish it from, and a receiver that treats them all as
   * recoverable is right.
   */
  int encode_pyrowave(int64_t frame_nr, pyrowave_encode_session_t &session, safe::mail_raw_t::queue_t<packet_t> &packets, stream_packets::destination_t channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    if (!session.prepare_packet()) {
      BOOST_LOG(error) << "PyroWave: nothing to send for this frame"sv;
      return -1;
    }

    const auto &encoded = session.bitstream();
    if (encoded.empty()) {
      return -1;
    }
    session.note_sent_frame(encoded.size());

    // One frame, one packet. The codec will also hand over a packet table, and raising a packet_t
    // for each entry is the mistake that looks right: every packet_t downstream becomes its own
    // frame on the wire, carrying its own frame header and this same frame number, so the client
    // would see a run of frames all claiming to be frame N, keep the first and discard the rest as
    // duplicates. The picture would be a fraction of itself with nothing logged anywhere.
    //
    // Nothing is lost by sending it whole: the bitstream delimits itself, so the decoder takes the
    // frame in one push, and the packet split only ever bought the chance to lose one packet and
    // still decode, which this transport does not offer anyway.
    auto packet = std::make_unique<packet_raw_generic>(std::vector<uint8_t> {encoded}, frame_nr, true);
    packet->contains_captured_content = session.output_contains_capture(frame_nr, frame_nr);
    packet->channel_data = channel_data;
    packet->frame_timestamp = frame_timestamp;
    packet->encode_done_timestamp = std::chrono::steady_clock::now();
    trace_packet_output(session, *packet, frame_nr, false);
    packet->trace_enqueue_attempted = packet->trace_packet != 0;
    if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("packet_enqueue", session).u("packet", packet->trace_packet));
    // PYROWORK01 BEGIN
    const auto work_receipt = session.take_work_receipt(frame_nr, encoded, packet->frame_data);
    if (work_receipt) packet->pyrowave_work_receipt.emplace(*work_receipt);
    // PYROWORK01 END
    packets->raise(std::move(packet));

    return 0;
  }
#endif

  int encode_nvenc(int64_t frame_nr, nvenc_encode_session_t &session, safe::mail_raw_t::queue_t<packet_t> &packets, stream_packets::destination_t channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    if (session.source_submissions && !record_source_submission(session.source_submissions, frame_nr, frame_timestamp, session)) {
      BOOST_LOG(error) << "Source-paced frame "sv << frame_nr << " has no emitted time; refusing to encode it"sv;
      return -1;
    }
    auto encoded_frame = session.encode_frame(frame_nr);
    auto encode_done_timestamp = std::chrono::steady_clock::now();
    if (encoded_frame.data.empty()) {
      BOOST_LOG(error) << "NvENC returned empty packet";
      return -1;
    }

    if (frame_nr != encoded_frame.frame_index) {
      BOOST_LOG(error) << "NvENC frame index mismatch " << frame_nr << " " << encoded_frame.frame_index;
    }

    auto packet = std::make_unique<packet_raw_generic>(std::move(encoded_frame.data), encoded_frame.frame_index, encoded_frame.idr);
    packet->contains_captured_content = session.output_contains_capture(packet->frame_index(), frame_nr);
    if (const auto setting = session.take_bitrate_observation(encoded_frame.frame_index)) {
      packet->encoder_setting.emplace(*setting);
    }
    packet->channel_data = channel_data;
    packet->after_ref_frame_invalidation = encoded_frame.after_ref_frame_invalidation;
    if (session.source_submissions) {
      // The packet keeps the time recorded for ITS index; a mismatch never borrows the current one.
      const auto emitted = session.source_submissions->take(static_cast<std::int64_t>(encoded_frame.frame_index));
      if (vrr_trace::enabled() && session.trace_encoder) {
        (void) session.trace_timing_submissions.take(static_cast<std::int64_t>(encoded_frame.frame_index), session.trace_encoder, true);
        vrr_trace::record(trace_encoder_event("source_submission_time_take", session).i("pts", encoded_frame.frame_index).u("available", !!emitted));
      }
      if (!emitted) {
        trace_packet_output(session, *packet, frame_nr, true);
        if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("output_refused", session).u("packet", packet->trace_packet).s("reason", "source_submission_time_unavailable"));
        BOOST_LOG(error) << "NvENC returned frame "sv << encoded_frame.frame_index
                         << " with no recorded source-paced submission; refusing to send it"sv;
        return -1;
      }
      frame_timestamp = steady_at_ns(emitted->emit_ns);
      packet->source_time_paced = emitted->source_time_paced;
      packet->source_clock_timestamp = true;
    }
    packet->frame_timestamp = frame_timestamp;
    packet->encode_done_timestamp = encode_done_timestamp;
    trace_packet_output(session, *packet, frame_nr, !!session.source_submissions);
    packet->trace_enqueue_attempted = packet->trace_packet != 0;
    if (vrr_trace::enabled() && session.trace_encoder) vrr_trace::record(trace_encoder_event("packet_enqueue", session).u("packet", packet->trace_packet));
    packets->raise(std::move(packet));

    return 0;
  }

  int encode(int64_t frame_nr, encode_session_t &session, safe::mail_raw_t::queue_t<packet_t> &packets, stream_packets::destination_t channel_data, std::optional<std::chrono::steady_clock::time_point> frame_timestamp) {
    int result = -1;
    if (vrr_trace::enabled() && session.trace_encoder) {
      session.trace_submission = vrr_trace::next_id();
      session.trace_submissions.put(frame_nr, session.trace_submission, session.trace_encoder);
      vrr_trace::record(trace_encoder_event("encode_call", session).u("submission", session.trace_submission).i("pts", frame_nr)
        .o("frame_timestamp_ns", vrr_trace::ns(frame_timestamp)));
    }
    // Covers early returns and exceptions as well as packets emitted before a later receive error.
    bool trace_returned = false;
    auto trace_call_end = util::fail_guard([&] {
      if (vrr_trace::enabled() && session.trace_encoder) {
        vrr_trace::record(trace_encoder_event("encode_result", session).u("submission", session.trace_submission).i("pts", frame_nr)
          .u("returned", trace_returned).i("result", result));
      }
    });
#ifdef POLARIS_BUILD_PYROWAVE
    if (auto pyrowave_session = dynamic_cast<pyrowave_encode_session_t *>(&session)) {
      result = encode_pyrowave(frame_nr, *pyrowave_session, packets, channel_data, frame_timestamp);
      if (result != 0) {
        invalidate_live_probe_reuse();
      }
      trace_returned = true;
      return result;
    }
#endif
    if (auto avcodec_session = dynamic_cast<avcodec_encode_session_t *>(&session)) {
      result = encode_avcodec(frame_nr, *avcodec_session, packets, channel_data, frame_timestamp);
    } else if (auto nvenc_session = dynamic_cast<nvenc_encode_session_t *>(&session)) {
      result = encode_nvenc(frame_nr, *nvenc_session, packets, channel_data, frame_timestamp);
    }
    if (result != 0) invalidate_live_probe_reuse();
    trace_returned = true;
    return result;
  }

  std::unique_ptr<avcodec_encode_session_t> make_avcodec_encode_session(
    platf::display_t *disp,
    const encoder_t &encoder,
    const config_t &config,
    int width,
    int height,
    std::unique_ptr<platf::avcodec_encode_device_t> encode_device,
    std::optional<bitrate_application::origin_t> opening_origin = std::nullopt
  ) {
    auto platform_formats = dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get());
    if (!platform_formats) {
      return nullptr;
    }

    const bool hardware_codec = platform_formats->avcodec_base_dev_type != AV_HWDEVICE_TYPE_NONE;
    const bool use_hardware_frames = hardware_codec && encode_device && encode_device->data;

    auto &video_format = encoder.codec_from_config(config);
    if (!video_format[encoder_t::PASSED] || !disp->is_codec_supported(video_format.name, config)) {
      BOOST_LOG(error) << encoder.name << ": "sv << video_format.name << " mode not supported"sv;
      return nullptr;
    }

    if (config.dynamicRange && !video_format[encoder_t::DYNAMIC_RANGE]) {
      BOOST_LOG(error) << video_format.name << ": dynamic range not supported"sv;
      return nullptr;
    }

    if (config.chromaSamplingType == 1 && !video_format[encoder_t::YUV444]) {
      BOOST_LOG(error) << video_format.name << ": YUV 4:4:4 not supported"sv;
      return nullptr;
    }

    auto codec = avcodec_find_encoder_by_name(video_format.name.c_str());
    if (!codec) {
      BOOST_LOG(error) << "Couldn't open ["sv << video_format.name << ']';

      return nullptr;
    }

    auto colorspace = encode_device->colorspace;
    auto sw_fmt = (colorspace.bit_depth == 8 && config.chromaSamplingType == 0)  ? platform_formats->avcodec_pix_fmt_8bit :
                  (colorspace.bit_depth == 8 && config.chromaSamplingType == 1)  ? platform_formats->avcodec_pix_fmt_yuv444_8bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 0) ? platform_formats->avcodec_pix_fmt_10bit :
                  (colorspace.bit_depth == 10 && config.chromaSamplingType == 1) ? platform_formats->avcodec_pix_fmt_yuv444_10bit :
                                                                                   AV_PIX_FMT_NONE;

    auto input_sw_fmt = sw_fmt;
    if (!use_hardware_frames && encoder.name == "nvenc"sv && sw_fmt == AV_PIX_FMT_NV12) {
      input_sw_fmt = AV_PIX_FMT_YUV420P;
    }

    if (!use_hardware_frames && input_sw_fmt != sw_fmt) {
      BOOST_LOG(info)
        << "Using software encoder input format ["sv << av_get_pix_fmt_name(input_sw_fmt)
        << "] instead of ["sv << av_get_pix_fmt_name(sw_fmt)
        << "] for codec ["sv << video_format.name << "] on the CPU capture path"sv;
    }

    // Allow up to 1 retry to apply the set of fallback options.
    //
    // Note: If we later end up needing multiple sets of
    // fallback options, we may need to allow more retries
    // to try applying each set.
    avcodec_ctx_t ctx;
    std::unique_ptr<bitrate_application::adapter_t> bitrate_observations;
    for (int retries = 0; retries < 2; retries++) {
      ctx.reset(avcodec_alloc_context3(codec));
      ctx->width = config.width;
      ctx->height = config.height;
      const auto fps = framerate_to_rational(config);
      ctx->time_base = AVRational {fps.den, fps.num};
      ctx->framerate = fps;

      switch (config.videoFormat) {
        case 0:
          // 10-bit h264 encoding is not supported by our streaming protocol
          assert(!config.dynamicRange);
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_H264_HIGH_444_PREDICTIVE : AV_PROFILE_H264_HIGH;
          break;

        case 1:
          // The client flag describes its request, but the capture path can
          // legitimately demote a live SDR session to 8-bit. Keep the codec
          // profile consistent with the frames the encoder actually receives.
          ctx->profile = hevc_profile_for_input(colorspace.bit_depth, config.chromaSamplingType);
          break;

        case 2:
          // AV1 supports both 8 and 10 bit encoding with the same Main profile
          // but YUV 4:4:4 sampling requires High profile
          ctx->profile = (config.chromaSamplingType == 1) ? AV_PROFILE_AV1_HIGH : AV_PROFILE_AV1_MAIN;
          break;
      }

      // B-frames delay decoder output, so never use them
      ctx->max_b_frames = 0;

      // Use an infinite GOP length since I-frames are generated on demand
      ctx->gop_size = encoder.flags & LIMITED_GOP_SIZE ?
                        std::numeric_limits<std::int16_t>::max() :
                        std::numeric_limits<int>::max();

      ctx->keyint_min = std::numeric_limits<int>::max();

      // Some client decoders have limits on the number of reference frames
      if (config.numRefFrames) {
        if (video_format[encoder_t::REF_FRAMES_RESTRICT]) {
          ctx->refs = config.numRefFrames;
        } else {
          BOOST_LOG(warning) << "Client requested reference frame limit, but encoder doesn't support it!"sv;
        }
      }

      // We forcefully reset the flags to avoid clash on reuse of AVCodecContext
      ctx->flags = 0;
      ctx->flags |= AV_CODEC_FLAG_CLOSED_GOP | AV_CODEC_FLAG_LOW_DELAY;

      ctx->flags2 |= AV_CODEC_FLAG2_FAST;

      auto avcodec_colorspace = avcodec_colorspace_from_sunshine_colorspace(colorspace);

      ctx->color_range = avcodec_colorspace.range;
      ctx->color_primaries = avcodec_colorspace.primaries;
      ctx->color_trc = avcodec_colorspace.transfer_function;
      ctx->colorspace = avcodec_colorspace.matrix;

      // Used by cbs::make_sps_hevc
      ctx->sw_pix_fmt = input_sw_fmt;

      if (use_hardware_frames) {
        avcodec_buffer_t encoding_stream_context;

        ctx->pix_fmt = platform_formats->avcodec_dev_pix_fmt;

        // Create the base hwdevice context
        auto buf_or_error = platform_formats->init_avcodec_hardware_input_buffer(encode_device.get());
        if (buf_or_error.has_right()) {
          return nullptr;
        }
        encoding_stream_context = std::move(buf_or_error.left());

        // If this encoder requires derivation from the base, derive the desired type
        if (platform_formats->avcodec_derived_dev_type != AV_HWDEVICE_TYPE_NONE) {
          avcodec_buffer_t derived_context;

          // Allow the hwdevice to prepare for this type of context to be derived
          if (encode_device->prepare_to_derive_context(platform_formats->avcodec_derived_dev_type)) {
            return nullptr;
          }

          auto err = av_hwdevice_ctx_create_derived(&derived_context, platform_formats->avcodec_derived_dev_type, encoding_stream_context.get(), 0);
          if (err) {
            char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
            BOOST_LOG(error) << "Failed to derive device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

            return nullptr;
          }

          encoding_stream_context = std::move(derived_context);
        }

        // Initialize avcodec hardware frames
        {
          avcodec_buffer_t frame_ref {av_hwframe_ctx_alloc(encoding_stream_context.get())};

          auto frame_ctx = (AVHWFramesContext *) frame_ref->data;
          frame_ctx->format = ctx->pix_fmt;
          frame_ctx->sw_format = input_sw_fmt;
          frame_ctx->height = ctx->height;
          frame_ctx->width = ctx->width;
          frame_ctx->initial_pool_size = 0;

          // Allow the hwdevice to modify hwframe context parameters
          encode_device->init_hwframes(frame_ctx);

          if (auto err = av_hwframe_ctx_init(frame_ref.get()); err < 0) {
            return nullptr;
          }

          ctx->hw_frames_ctx = av_buffer_ref(frame_ref.get());
        }

        ctx->slices = config.slicesPerFrame;
      } else /* software */ {
        ctx->pix_fmt = input_sw_fmt;

        if (hardware_codec) {
          BOOST_LOG(info)
            << "Using software input frames for codec ["sv << video_format.name
            << "] because the active capture backend does not expose a hardware upload device"sv;
        }

        // Clients will request for the fewest slices per frame to get the
        // most efficient encode, but we may want to provide more slices than
        // requested to ensure we have enough parallelism for good performance.
        ctx->slices = std::max(config.slicesPerFrame, config::video.min_threads);
      }

      if (encoder.flags & SINGLE_SLICE_ONLY) {
        ctx->slices = 1;
      }

      ctx->thread_type = FF_THREAD_SLICE;
      ctx->thread_count = ctx->slices;

      AVDictionary *options {nullptr};
      auto handle_option = [&options, &config](const encoder_t::option_t &option) {
        std::visit(
          util::overloaded {
            [&](int v) {
              av_dict_set_int(&options, option.name.c_str(), v, 0);
            },
            [&](int *v) {
              av_dict_set_int(&options, option.name.c_str(), *v, 0);
            },
            [&](std::optional<int> *v) {
              if (*v) {
                av_dict_set_int(&options, option.name.c_str(), **v, 0);
              }
            },
            [&](const std::function<int()> &v) {
              av_dict_set_int(&options, option.name.c_str(), v(), 0);
            },
            [&](const std::string &v) {
              av_dict_set(&options, option.name.c_str(), v.c_str(), 0);
            },
            [&](std::string *v) {
              if (!v->empty()) {
                av_dict_set(&options, option.name.c_str(), v->c_str(), 0);
              }
            },
            [&](const std::function<const std::string(const config_t &cfg)> &v) {
              av_dict_set(&options, option.name.c_str(), v(config).c_str(), 0);
            }
          },
          option.value
        );
      };

      // Apply common options, then format-specific overrides
      for (auto &option : video_format.common_options) {
        handle_option(option);
      }
      for (auto &option : (config.dynamicRange ? video_format.hdr_options : video_format.sdr_options)) {
        handle_option(option);
      }
      if (config.chromaSamplingType == 1) {
        for (auto &option : (config.dynamicRange ? video_format.hdr444_options : video_format.sdr444_options)) {
          handle_option(option);
        }
      }
      if (retries > 0) {
        for (auto &option : video_format.fallback_options) {
          handle_option(option);
        }
      }

      auto bitrate = config.bitrate * 1000;
      ctx->rc_max_rate = bitrate;
      ctx->bit_rate = bitrate;

      if (encoder.flags & CBR_WITH_VBR) {
        // Ensure rc_max_bitrate != bit_rate to force VBR mode
        ctx->bit_rate--;
      } else {
        ctx->rc_min_rate = bitrate;
      }

      if (encoder.flags & RELAXED_COMPLIANCE) {
        ctx->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
      }

      if (!(encoder.flags & NO_RC_BUF_LIMIT)) {
        if (!use_hardware_frames && (ctx->slices > 1 || config.videoFormat == 1)) {
          // Use a larger rc_buffer_size for software encoding when slices are enabled,
          // because libx264 can severely degrade quality if the buffer is too small.
          // libx265 encounters this issue more frequently, so always scale the
          // buffer by 1.5x for software HEVC encoding.
          ctx->rc_buffer_size = bitrate / ((config.framerate * 10) / 15);
        } else {
          ctx->rc_buffer_size = bitrate / config.framerate;

#ifndef __APPLE__
          if (encoder.name == "nvenc" && config::video.nv_legacy.vbv_percentage_increase > 0) {
            ctx->rc_buffer_size = static_cast<int>(nvenc::grown_vbv_buffer_bits(
              ctx->rc_buffer_size, config::video.nv_legacy.vbv_percentage_increase, std::numeric_limits<int>::max()
            ));
          }
#endif
        }
      }

      // Allow platform options first, then apply user-level NVENC overrides.
      encode_device->init_codec_options(ctx.get(), &options);
      apply_nvenc_split_encode_mode(ctx.get(), encoder, video_format, &options);

      const bitrate_application::avcodec_rate_t rate_before {
        ctx->bit_rate, ctx->rc_min_rate, ctx->rc_max_rate, (encoder.flags & CBR_WITH_VBR) != 0
      };

      if (auto status = avcodec_open2(ctx.get(), codec, &options)) {
        char err_str[AV_ERROR_MAX_STRING_SIZE] {0};

        if (!video_format.fallback_options.empty() && retries == 0) {
          BOOST_LOG(info)
            << "Retrying with fallback configuration options for ["sv << video_format.name << "] after error: "sv
            << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);

          continue;
        } else {
          // A probe asks every format, and a GPU without one simply answers no.
          BOOST_LOG(encoder_probe_in_progress ? info : error)
            << "Could not open codec ["sv
            << video_format.name << "]: "sv
            << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, status);

          return nullptr;
        }
      }

      // This final successful attempt owns its own incarnation. Failed retries
      // issue no opening observation; exact pre/post representation is retained.
      bitrate_observations.reset(new (std::nothrow) bitrate_application::adapter_t(
        config.session_generation, bitrate_application::backend_e::avcodec));
      if (bitrate_observations) bitrate_observations->avcodec_open_success(opening_origin, rate_before, {
        ctx->bit_rate, ctx->rc_min_rate, ctx->rc_max_rate, (encoder.flags & CBR_WITH_VBR) != 0
      });

      // Report codec read-back after FFmpeg has applied driver constraints.
#ifdef POLARIS_BUILD_VAAPI
      if (encoder.name == "vaapi") va::log_effective_tuning(ctx.get());
#endif
      // Successfully opened the codec
      break;
    }

    auto software_frame_fmt = input_sw_fmt;
    if (!use_hardware_frames) {
      auto resolved_fmt = static_cast<AVPixelFormat>(ctx->pix_fmt);
      if (resolved_fmt != AV_PIX_FMT_NONE) {
        software_frame_fmt = resolved_fmt;
      }

      if (software_frame_fmt != input_sw_fmt) {
        BOOST_LOG(info)
          << "Codec ["sv << video_format.name << "] resolved software input format ["sv
          << av_get_pix_fmt_name(software_frame_fmt) << "] from requested ["sv
          << av_get_pix_fmt_name(input_sw_fmt) << ']';
      }
    }

    avcodec_frame_t frame {av_frame_alloc()};
    frame->format = ctx->pix_fmt;
    frame->width = ctx->width;
    frame->height = ctx->height;
    frame->color_range = ctx->color_range;
    frame->color_primaries = ctx->color_primaries;
    frame->color_trc = ctx->color_trc;
    frame->colorspace = ctx->colorspace;
    frame->chroma_location = ctx->chroma_sample_location;

    const auto frame_hdr_metadata = encode_device->hdr_metadata;

    // Attach HDR metadata to the AVFrame
    if (colorspace_is_hdr(colorspace)) {
      if (frame_hdr_metadata) {
        const auto &hdr_metadata = *frame_hdr_metadata;
        auto mdm = av_mastering_display_metadata_create_side_data(frame.get());

        mdm->display_primaries[0][0] = av_make_q(hdr_metadata.displayPrimaries[0].x, 50000);
        mdm->display_primaries[0][1] = av_make_q(hdr_metadata.displayPrimaries[0].y, 50000);
        mdm->display_primaries[1][0] = av_make_q(hdr_metadata.displayPrimaries[1].x, 50000);
        mdm->display_primaries[1][1] = av_make_q(hdr_metadata.displayPrimaries[1].y, 50000);
        mdm->display_primaries[2][0] = av_make_q(hdr_metadata.displayPrimaries[2].x, 50000);
        mdm->display_primaries[2][1] = av_make_q(hdr_metadata.displayPrimaries[2].y, 50000);

        mdm->white_point[0] = av_make_q(hdr_metadata.whitePoint.x, 50000);
        mdm->white_point[1] = av_make_q(hdr_metadata.whitePoint.y, 50000);

        mdm->min_luminance = av_make_q(hdr_metadata.minDisplayLuminance, 10000);
        mdm->max_luminance = av_make_q(hdr_metadata.maxDisplayLuminance, 1);

        mdm->has_luminance = hdr_metadata.maxDisplayLuminance != 0 ? 1 : 0;
        mdm->has_primaries = hdr_metadata.displayPrimaries[0].x != 0 ? 1 : 0;

        if (hdr_metadata.maxContentLightLevel != 0 || hdr_metadata.maxFrameAverageLightLevel != 0) {
          auto clm = av_content_light_metadata_create_side_data(frame.get());

          clm->MaxCLL = hdr_metadata.maxContentLightLevel;
          clm->MaxFALL = hdr_metadata.maxFrameAverageLightLevel;
        }
      } else {
        BOOST_LOG(error) << "Couldn't attach HDR metadata when colorspace selection indicates it should have one";
      }
    }

    std::unique_ptr<platf::avcodec_encode_device_t> encode_device_final;

    if (!encode_device->data) {
      auto software_encode_device = std::make_unique<avcodec_software_encode_device_t>();

      if (software_encode_device->init(width, height, frame.get(), software_frame_fmt, use_hardware_frames)) {
        return nullptr;
      }
      software_encode_device->colorspace = colorspace;
      software_encode_device->hdr_metadata = frame_hdr_metadata;

      encode_device_final = std::move(software_encode_device);
    } else {
      encode_device_final = std::move(encode_device);
    }

    if (encode_device_final->set_frame(frame.release(), ctx->hw_frames_ctx)) {
      return nullptr;
    }

    encode_device_final->apply_colorspace();

    std::optional<conversion_request_t> conversion_request;
    if (use_hardware_frames) {
      conversion_request = make_conversion_request(
        encoder,
        config,
        colorspace,
        platform_formats->dev_type
      );
    } else {
      auto frame_format = frame_format_from_av_pix_fmt(software_frame_fmt);
      if (frame_format == platf::frame_format_e::unknown) {
        BOOST_LOG(error)
          << "Could not derive software avcodec conversion request from pixel format ["sv
          << av_get_pix_fmt_name(software_frame_fmt) << ']';
        return nullptr;
      }

      conversion_request = conversion_request_t {
        .target_format = frame_format,
        .target_residency = platf::frame_residency_e::cpu,
        .target_device = platf::mem_type_e::system,
      };
    }
    if (!conversion_request) {
      BOOST_LOG(error) << "Could not derive avcodec conversion request from encoder configuration"sv;
      return nullptr;
    }

    auto converter = std::make_unique<encode_device_frame_converter_t<platf::avcodec_encode_device_t>>(
      "avcodec_encode_device"sv,
      std::move(encode_device_final),
      *conversion_request
    );

    BOOST_LOG(info)
      << "Using frame converter "sv << logging::bracket(std::string(converter->name()))
      << " target_device="sv << from_mem_type(conversion_request->target_device)
      << " target_residency="sv << platf::from_frame_residency(conversion_request->target_residency)
      << " target_format="sv << platf::from_frame_format(conversion_request->target_format);
    stream_stats::update_encode_path_metadata(
      std::string(from_mem_type(conversion_request->target_device)),
      conversion_request->target_residency,
      conversion_request->target_format
    );

    const auto runtime_bitrate_supported = ffmpeg_nvenc_runtime_bitrate_supported(
      encoder.name,
      ctx->codec && ctx->codec->name ? std::string_view {ctx->codec->name} : std::string_view {}
    );
    auto session = std::make_unique<avcodec_encode_session_t>(
      std::move(ctx),
      std::move(converter),
      *conversion_request,

      // 0 ==> don't inject, 1 ==> inject for h264, 2 ==> inject for hevc
      config.videoFormat <= 1 ? (1 - (int) video_format[encoder_t::VUI_PARAMETERS]) * (1 + config.videoFormat) : 0,
      runtime_bitrate_supported
    );

    session->bitrate_observations = std::move(bitrate_observations);
    if (session->bitrate_observations) session->bitrate_observations->publish_usable_avcodec_open();

    return session;
  }

  std::unique_ptr<nvenc_encode_session_t> make_nvenc_encode_session(const encoder_t &encoder, const config_t &client_config, std::unique_ptr<platf::nvenc_encode_device_t> encode_device) {
    if (!encode_device->init_encoder(client_config, encode_device->colorspace)) {
      return nullptr;
    }

    auto conversion_request = make_conversion_request(
      encoder,
      client_config,
      encode_device->colorspace,
      encoder.platform_formats ? encoder.platform_formats->dev_type : platf::mem_type_e::unknown
    );
    if (!conversion_request) {
      BOOST_LOG(error) << "Could not derive nvenc conversion request from encoder configuration"sv;
      return nullptr;
    }

    auto converter = std::make_unique<encode_device_frame_converter_t<platf::nvenc_encode_device_t>>(
      "nvenc_encode_device"sv,
      std::move(encode_device),
      *conversion_request
    );

    BOOST_LOG(info)
      << "Using frame converter "sv << logging::bracket(std::string(converter->name()))
      << " target_device="sv << from_mem_type(conversion_request->target_device)
      << " target_residency="sv << platf::from_frame_residency(conversion_request->target_residency)
      << " target_format="sv << platf::from_frame_format(conversion_request->target_format);
    stream_stats::update_encode_path_metadata(
      std::string(from_mem_type(conversion_request->target_device)),
      conversion_request->target_residency,
      conversion_request->target_format
    );

    auto session = std::make_unique<nvenc_encode_session_t>(std::move(converter), *conversion_request);
    if (auto *device = session->device(); device && device->nvenc) {
      device->nvenc->publish_usable_bitrate_open();
    }
    return session;
  }

  /**
   * @param refused_for_good Set when the session could not be built for a reason that will still be
   *        true the next time it is tried with this client and this display. A caller that rebuilds
   *        on failure has to stop instead, because every rebuild refuses identically and the client
   *        sees a stream that never starts with nothing to say why.
   */
  std::unique_ptr<encode_session_t> make_encode_session(const std::shared_ptr<platf::display_t> &disp, const encoder_t &encoder, const config_t &config, int width, int height, std::unique_ptr<platf::encode_device_t> encode_device, bool *refused_for_good = nullptr, std::optional<bitrate_application::origin_t> opening_origin = std::nullopt) {
    std::unique_ptr<encode_session_t> session;
#ifdef POLARIS_BUILD_PYROWAVE
    if (dynamic_cast<platf::pyrowave_encode_device_t *>(encode_device.get())) {
      // The stream's size, not the captured display's, which is what width and height are here. It
      // is the size the client created its decoder with and the size this codec writes into every
      // frame's sequence header, and a decoder handed a size it did not expect drops the frame with
      // a line about the dimensions and nothing about the picture. Capture gets scaled to fit inside
      // it instead, which is what every other encoder here does through its converter.
      // chromaSamplingType is the attribute Moonlight already sends and Polaris already parses,
      // so 4:4:4 needs no mechanism of its own: the client sets it because it asked for the 4:4:4
      // format, and this reads it.
      const auto chroma = config.chromaSamplingType == 1 ? pyrowave_encode::chroma_e::yuv444
                                                         : pyrowave_encode::chroma_e::yuv420;

      // The range the stream actually has, which is not the same as the range the client asked for.
      // colorspace_from_client_config has already weighed the request against whether this display is
      // in HDR and whether its metadata could be read, and the answer it reached is the one the client
      // was told through the HDR metadata on the control stream. Encoding anything else would mean the
      // picture and its description disagree.
      const auto range = colorspace_is_hdr(encode_device->colorspace)
                           ? pyrowave_encode::dynamic_range_e::hdr10
                           : pyrowave_encode::dynamic_range_e::sdr;

      // And a client that negotiated HDR and cannot be given it is told so, rather than served SDR
      // under an HDR agreement. This codec's colourimetry is agreed by a profile token before a frame
      // is sent, and the client builds its whole presentation from that: a ten bit PQ swapchain,
      // sixteen bit planes, the BT.2020 matrix. Handing it full range Rec. 709 through all of that is
      // a dark, oversaturated picture with nothing anywhere to say why.
      //
      // Reached when the display is not in HDR, or its metadata could not be read, which the ANNOUNCE
      // gate cannot know: it deliberately does not open a display. So this is where it is caught, and
      // failing here fails the session with a line rather than streaming something wrong.
      if (config.dynamicRange != 0 && range != pyrowave_encode::dynamic_range_e::hdr10) {
        BOOST_LOG(error) << "PyroWave: this client negotiated HDR and the captured display is not in "sv
                         << "HDR, so there is no honest stream to give it"sv;
        // The client agreed its colourimetry before the stream began and the display is not in HDR.
        // Neither changes by trying again, so this ends the stream rather than being refused once a
        // frame for as long as the client keeps reconnecting.
        if (refused_for_good) {
          *refused_for_good = true;
        }
        return nullptr;
      }

      auto pyrowave_session = pyrowave_encode::make_session(config.width, config.height, chroma, range);
      if (!pyrowave_session) {
        invalidate_live_probe_reuse();
        return nullptr;
      }

      // The session works out its own per frame budget, because it has to do it again every time
      // adaptive bitrate moves the target.
      const auto fps = config.framerate > 0 ? config.framerate : 60;
      BOOST_LOG(info) << "PyroWave: "sv << config.width << 'x' << config.height << ' '
                      << (chroma == pyrowave_encode::chroma_e::yuv444 ? "4:4:4"sv : "4:2:0"sv)
                      << (range == pyrowave_encode::dynamic_range_e::hdr10 ? " HDR10"sv : " SDR"sv)
                      << " at "sv << fps << " fps, up to "sv
                      << pyrowave_encode_session_t::frame_budget(config.bitrate, fps)
                      << " bytes a frame"sv;
      session = std::make_unique<pyrowave_encode_session_t>(std::move(pyrowave_session), fps,
                                                           config.bitrate, range);
      session->capture_display_owner = disp;
      return session;
    }
#endif
    if (dynamic_cast<platf::avcodec_encode_device_t *>(encode_device.get())) {
      auto avcodec_encode_device = boost::dynamic_pointer_cast<platf::avcodec_encode_device_t>(std::move(encode_device));
      session = make_avcodec_encode_session(disp.get(), encoder, config, width, height, std::move(avcodec_encode_device), opening_origin);
      if (session) session->capture_display_owner = disp;
    } else if (dynamic_cast<platf::nvenc_encode_device_t *>(encode_device.get())) {
      auto nvenc_encode_device = boost::dynamic_pointer_cast<platf::nvenc_encode_device_t>(std::move(encode_device));
      session = make_nvenc_encode_session(encoder, config, std::move(nvenc_encode_device));
      if (session) session->capture_display_owner = disp;
    }
    if (!session) invalidate_live_probe_reuse();
    return session;
  }

  /**
   * End a stream its encoder can never produce a picture for, and have the client told why.
   *
   * Raising the shutdown event alone ended the stream with a bare disconnect. A Moonlight client
   * reads that as a dropped connection and reconnects, Nova up to four times, and each new session
   * met the same refusal before the client gave up with a generic error. With this raised first, the
   * session's control thread ends the stream with the frame conversion termination code instead,
   * which the client shows as a fatal video encoding error and does not reconnect into. First, so
   * that whoever sees the shutdown already sees why.
   */
  void end_stream_encoder_cannot_serve(const safe::mail_t &mail) {
    mail->event<bool>(mail::frame_conversion_failed)->raise(true);
#ifdef POLARIS_TESTS
    if (capture_terminal_test_hook) (*capture_terminal_test_hook)();
#endif
    mail->event<bool>(mail::shutdown)->raise(true);
  }

  /**
   * One session generation's source-time pacing (Polaris #216). encode_published_displays() holds
   * it across every display reopen and encoder recreation, so neither can reset what was emitted or
   * clear a latched fallback. Absent for every session that is not eligible.
   */
  struct source_pacing_session_t {
    explicit source_pacing_session_t(const config_t &config):
        generation {rate_of(config)} {
      if (vrr_trace::enabled()) {
        trace_id = vrr_trace::next_id();
        vrr_trace::record(vrr_trace::event_t("generation_open").u("generation", trace_id).u("session_generation", config.session_generation));
      }
    }

    ~source_pacing_session_t() {
      if (trace_id) vrr_trace::record(vrr_trace::event_t("generation_end").u("generation", trace_id).s("mode", vrr_pacing::name(generation.mode()))
        .o("last_emitted_ns", generation.last_emitted_ns()));
    }
    std::uint64_t trace_id = 0;

    static vrr_pacing::rate_t rate_of(const config_t &config) {
      const auto rate = encoding_framerate_to_rational(config);
      return {rate.num, rate.den};
    }

    vrr_pacing::generation_t generation;
    /// An IDR request no successfully submitted frame has carried yet.
    bool idr_pending = false;
    /// Source-relative cadence: the previous committed source frame's time and its encode handoff.
    std::optional<std::int64_t> last_source_ns;
    std::optional<std::int64_t> last_handoff_ns;
  };

  /// What prevents source pacing on this display and encoder, or nullopt when it can be paced.
  static std::optional<vrr_pacing::event_e> source_pacing_unsupported(
    const config_t &config,
    const platf::display_t &display,
    encode_session_t &session,
    const vrr_pacing::generation_t &generation
  ) {
    // H.264 or HEVC SDR through an encoder that encodes in encode(), after the authority gate.
    if ((config.videoFormat != 0 && config.videoFormat != 1) || config.dynamicRange != 0 || !generation.rate_valid() ||
        (!dynamic_cast<avcodec_encode_session_t *>(&session) && !dynamic_cast<nvenc_encode_session_t *>(&session))) {
      return vrr_pacing::event_e::unsupported_codec;
    }
    // Only the owned private compositor's source-driven ext-image-copy route can be proven. A desktop
    // or unowned compositor (no retained lease) keeps the fixed-rate loop exactly.
    if (display.capture_timing.pacing != platf::capture_pacing_e::source_driven ||
        display.capture_timing.presentation != platf::presentation_clock_e::ext_image_copy_monotonic ||
        !display.compositor_lease()) {
      return vrr_pacing::event_e::unsupported_route;
    }
    return std::nullopt;
  }

  /// Turn on per-submission time keeping for a paced encoder session.
  static void enable_source_submissions(encode_session_t &session) {
    if (vrr_trace::enabled() && session.trace_encoder) {
      session.trace_timing_submissions.clear(session.trace_encoder, "source_timing_enabled_reset");
      vrr_trace::record(trace_encoder_event("source_timing_enabled", session));
    }
    if (auto *av = dynamic_cast<avcodec_encode_session_t *>(&session)) {
      av->source_submissions.emplace();
    } else if (auto *nv = dynamic_cast<nvenc_encode_session_t *>(&session)) {
      nv->source_submissions.emplace();
    }
  }

  /// Back to the encoder's own timestamp handling, for a session that is not source paced after all.
  static void disable_source_submissions(encode_session_t &session) {
    if (vrr_trace::enabled() && session.trace_encoder) {
      session.trace_timing_submissions.clear(session.trace_encoder, "source_timing_disabled");
      vrr_trace::record(trace_encoder_event("source_timing_disabled", session));
    }
    if (auto *av = dynamic_cast<avcodec_encode_session_t *>(&session)) {
      av->source_submissions.reset();
    } else if (auto *nv = dynamic_cast<nvenc_encode_session_t *>(&session)) {
      nv->source_submissions.reset();
    }
  }

  /// Mark whether the next submission is the effective source-time path's (sets the packet flag).
  static void mark_next_source_submission(encode_session_t &session, bool source_time_paced) {
    if (auto *av = dynamic_cast<avcodec_encode_session_t *>(&session); av && av->source_submissions) {
      av->source_submissions->next_source_time_paced = source_time_paced;
    } else if (auto *nv = dynamic_cast<nvenc_encode_session_t *>(&session); nv && nv->source_submissions) {
      nv->source_submissions->next_source_time_paced = source_time_paced;
    }
  }

  /// One value-only observation for the diagnostics. Never carries live authority.
  static void record_source_pacing_event(
    const config_t &config,
    vrr_pacing::mode_e mode,
    vrr_pacing::event_e event,
    const platf::image_provenance_t *frame = nullptr,
    std::optional<std::int64_t> emitted_source_ns = std::nullopt
  ) {
    vrr_pacing::receipt_t receipt;
    receipt.session_generation = config.session_generation;
    if (frame) {
      receipt.capture_generation = frame->capture_generation_id;
      receipt.capture_epoch = frame->capture_epoch_id;
      receipt.source_sequence = frame->source_sequence;
    }
    receipt.mode = mode;
    receipt.event = event;
    if (event == vrr_pacing::event_e::accepted_source) receipt.emitted_source_ns = emitted_source_ns;
    receipt.observed_steady_ns = steady_ns_of(std::chrono::steady_clock::now()).value_or(-1);
    if (vrr_trace::enabled()) {
      vrr_trace::pacing_observation_t observation;
      const bool accepted = stream_stats::record_vrr_pacing_event(receipt, &observation);
      vrr_trace::record_pacing_receipt(receipt, accepted, observation);
    } else {
      (void) stream_stats::record_vrr_pacing_event(receipt);
    }
  }

  static vrr_pacing::source_frame_t source_frame_of(const platf::image_provenance_t &provenance) {
    return {
      provenance.capture_epoch_id,
      provenance.source_sequence,
      provenance.source_time.result,
      provenance.source_time.source_steady_ns,
      provenance.source_time.uncertainty_ns,
    };
  }

  /// A receipt meaning this epoch can never map (its route is not proven), as opposed to one frame.
  static bool receipt_route_unproven(vrr_clock::source_time_e result) {
    using r = vrr_clock::source_time_e;
    return result == r::not_observed || result == r::no_presentation_clock || result == r::proof_unavailable ||
           result == r::namespace_unverified || result == r::identity_unverified || result == r::mapping_invalid ||
           result == r::clock_domain_unverified;
  }

  // The unchanged helper invokes this view only inside its original locked
  // callback. It forwards once and carries the one poll result already consumed
  // for this operation, without consulting current broker/trace state again.
  struct bitrate_application_view_t {
    using bitrate_update_e = encode_session_t::bitrate_update_e;
    encode_session_t &session;
    std::optional<bitrate_application::origin_t> origin;
    bitrate_update_e update_bitrate(int kbps) {
      if (auto *native = dynamic_cast<nvenc_encode_session_t *>(&session)) {
        return native->update_bitrate_observed(kbps, origin);
      }
      return session.update_bitrate(kbps);
    }
  };

  static std::optional<bitrate_application::origin_t> bitrate_application_origin(
      const std::optional<adaptive_bitrate::live_bitrate_request_t> &request) noexcept {
    if (!request) return std::nullopt;
    return bitrate_application::origin_t {request->revision, request->target_bitrate_kbps};
  }

  namespace bitrate {
    // Preserve the production caller's single poll and session interface while
    // retaining that request's origin in the real locked update callback.
    template<class Record>
    result_t apply_after_encode(const std::optional<adaptive_bitrate::live_bitrate_request_t> &request,
                               encode_session_t &session, int &applied_bitrate, std::int64_t next_frame_index,
                               bool trace, Record &&record) {
      bitrate_application_view_t view {session, bitrate_application_origin(request)};
      return video::bitrate::apply_after_encode<bitrate_application_view_t, Record>(
        request, view, applied_bitrate, next_frame_index, trace, std::forward<Record>(record));
    }
  }  // namespace bitrate

  void encode_run(
    int &frame_nr,  // Store progress of the frame number
    safe::mail_t mail,
    img_event_t images,
    config_t &config,
    std::shared_ptr<platf::display_t> disp,
    std::unique_ptr<platf::encode_device_t> encode_device,
    safe::signal_t &reinit_event,
    safe::signal_t &reinit_request_event,
    const encoder_t &encoder,
    stream_packets::destination_t channel_data,
    packet_queue_t packets,
    bool &session_initialized,
    source_pacing_session_t *pacing_state = nullptr
  ) {
    // A disable/rollback may have superseded the target while a former
    // FFmpeg encoder was being retired. Use the latest pending request.
    std::optional<bitrate_application::origin_t> opening_origin;
    if (const auto request = adaptive_bitrate::get_live_bitrate_request()) {
      config.bitrate = request->target_bitrate_kbps;
      if (!encoder_probe_active() && !config.input_only) opening_origin = bitrate_application_origin(request);
    }
    bool refused_for_good = false;
    auto session = make_encode_session(disp, encoder, config, disp->width, disp->height,
                                       std::move(encode_device), &refused_for_good, opening_origin);
    session_initialized = static_cast<bool>(session);
    if (!session) {
      adaptive_bitrate::set_runtime_update_supported(
        false,
        "encoder_session_init_failed"
      );
      if (refused_for_good) {
        // Returning alone leaves the host to build this session again, which is right for a failure
        // that might not repeat and wrong for one that cannot do anything else.
        end_stream_encoder_cannot_serve(mail);
      }
      return;
    }

    // Native CUDA NVENC opens while make_encode_device builds its device, before the poll above can
    // move config.bitrate to a newer target, and is not reopened here. Start this session's trace,
    // readiness and applied rate from what its SDK accepted; a newer target then reaches the encoder
    // through the update after the first encode. Other sessions opened at config.bitrate.
    if (const auto *native = dynamic_cast<const nvenc_encode_session_t *>(session.get())) {
      config.bitrate = bitrate::opened_bitrate_kbps(native->accepted_bitrate_kbps(), config.bitrate);
    }

    trace_encoder_open(*session, config, pacing_state ? std::optional {pacing_state->trace_id} : std::nullopt, false);

    // Own observations at the detecting branch, including branches the existing stats omit.
    auto observe = [&](const char *seam, const char *branch, vrr_pacing::mode_e before,
                       const source_pacing_session_t *attached, const platf::image_provenance_t *image = nullptr,
                       std::string_view reason = "observed", std::optional<int> authority = std::nullopt) {
      if (!vrr_trace::enabled()) return;
      auto e = trace_encoder_event("pacing_decision", *session).s("seam", seam).s("branch", branch)
        .u("generation_object_present", pacing_state != nullptr).s("mode_before", vrr_pacing::name(before))
        .u("attached_after", attached != nullptr).s("reason", reason);
      if (pacing_state) e.s("mode_after", vrr_pacing::name(pacing_state->generation.mode())).o("last_emitted_ns", pacing_state->generation.last_emitted_ns());
      else e.n("mode_after").n("last_emitted_ns");
      if (authority) e.i("authority", *authority); else e.n("authority");
      if (image) trace_image_fields(e, *image);
      vrr_trace::record(e);
    };

    // Source-time pacing applies to this encoder session only when the generation is eligible and the
    // display, codec and encoder can carry it. Otherwise this session paces exactly as before.
    source_pacing_session_t *pacing = nullptr;
    if (pacing_state) {
      if (const auto unsupported = source_pacing_unsupported(config, *disp, *session, pacing_state->generation)) {
        const auto mode_before = pacing_state->generation.mode();
        record_source_pacing_event(config, vrr_pacing::mode_e::unsupported, *unsupported);
        // A route that stops being pace-able after emissions keeps their order, as a latched fallback.
        if (pacing_state->generation.last_emitted_ns()) {
          pacing_state->generation.latch();
          pacing = pacing_state;
        }
        observe("encoder_open", "unsupported", mode_before, pacing, nullptr, vrr_pacing::name(*unsupported));
      } else {
        pacing = pacing_state;
        observe("encoder_open", "source_eligible", pacing->generation.mode(), pacing);
      }
      if (pacing) enable_source_submissions(*session);
    }

    bool bitrate_session_recreation_pending = false;
    std::weak_ptr<const bitrate_provenance::current_setting_t> current_bitrate_setting;
    if (const auto *native = dynamic_cast<const nvenc_encode_session_t *>(session.get())) {
      current_bitrate_setting = native->current_bitrate_setting();
    }
    adaptive_bitrate::set_runtime_update_supported(
      session->supports_runtime_bitrate_update(),
      {},
      config.bitrate,
      session->supports_in_place_bitrate_update(),
      session->minimum_in_place_bitrate_kbps(),
      current_bitrate_setting
    );
    auto runtime_bitrate_guard = util::fail_guard([&bitrate_session_recreation_pending] {
      if (!bitrate_session_recreation_pending) {
        adaptive_bitrate::set_runtime_update_supported(false, "encoder_session_ended");
      }
    });

    // As a workaround for NVENC hangs and to generally speed up encoder reinit,
    // we will complete the encoder teardown in a separate thread if supported.
    // This will move expensive processing off the encoder thread to allow us
    // to restart encoding as soon as possible. For cases where the NVENC driver
    // hang occurs, this thread may probably never exit, but it will allow
    // streaming to continue without requiring a full restart of Sunshine.
    auto fail_guard = util::fail_guard([&encoder, &session] {
      session->retire_bitrate_observations();
      if (encoder.flags & ASYNC_TEARDOWN) {
        std::thread encoder_teardown_thread {[session = std::move(session)]() mutable {
          BOOST_LOG(info) << "Starting async encoder teardown";
          session.reset();
          BOOST_LOG(info) << "Async encoder teardown complete";
        }};
        encoder_teardown_thread.detach();
      }
    });

    // set max frame time based on client-requested target framerate.
    double minimum_fps_target = (config::video.minimum_fps_target > 0.0) ? config::video.minimum_fps_target * 1000 : std::max(config.encodingFramerate / 5, 10000);
    auto max_frametime = std::chrono::nanoseconds(1000ms) * 1000 / minimum_fps_target;
    auto encode_frame_threshold = encoding_frame_interval(config);
    auto frame_variation_threshold = encode_frame_threshold / 4;
    if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("loop_constants", *session)
      .d("wait_timeout_ns", max_frametime.count()).o("legacy_encode_interval_ns", vrr_clock::exact_ns(encode_frame_threshold))
      .o("legacy_frame_variation_ns", vrr_clock::exact_ns(frame_variation_threshold)).i("idr_backoff_ns", std::chrono::duration_cast<std::chrono::nanoseconds>(1ms).count()));
    BOOST_LOG(info) << "Minimum FPS target set to ~"sv << (minimum_fps_target / 2000) << "fps ("sv << max_frametime * 2 << ")"sv;
    BOOST_LOG(info) << "Encoding Frame threshold: "sv << encode_frame_threshold;
    frame_timestamp_pacer_t frame_timestamp_pacer {encode_frame_threshold, frame_variation_threshold};

    auto shutdown_event = mail->event<bool>(mail::shutdown);
    auto idr_events = mail->event<bool>(mail::idr);
    auto invalidate_ref_frames_events = mail->event<std::pair<int64_t, int64_t>>(mail::invalidate_ref_frames);

    {
      // Load a dummy image into the AVFrame to ensure we have something to encode
      // even if we timeout waiting on the first frame. This is a relatively large
      // allocation which can be freed immediately after convert(), so we do this
      // in a separate scope.
      std::shared_ptr<platf::img_t> dummy_img;
#ifdef __linux__
      if (auto *av_session = dynamic_cast<avcodec_encode_session_t *>(session.get());
          av_session &&
          av_session->conversion_request.target_residency == platf::frame_residency_e::gpu &&
          (av_session->conversion_request.target_device == platf::mem_type_e::cuda ||
           av_session->conversion_request.target_device == platf::mem_type_e::vaapi) &&
          labwc_gpu_native_override_active()) {
        dummy_img = make_gpu_dummy_img(config.width, config.height);
      } else
#endif
      {
        dummy_img = disp->alloc_img();
      }
      if (!dummy_img || disp->dummy_img(dummy_img.get())) {
        invalidate_live_probe_reuse();
        return;
      }

      auto dummy_frame = make_frame(dummy_img);
      if (session->convert(dummy_frame)) {
        invalidate_live_probe_reuse();
        return;
      }
      trace_surface(*session, nullptr, "dummy_initialization");
    }

    if (config.input_only) {
      BOOST_LOG(info) << "Input only session, video will not be captured."sv;

      // Recheck after dummy-frame conversion, which can block in a driver.
      if (shutdown_event->peek() || !images->running() || reinit_event.peek()) return;
      // Encode the dummy img only once
      if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("submission_intent", *session).i("pts", frame_nr)
        .u("reused_surface", 0).s("loop_branch", "input_only_dummy"));
      if (encode(frame_nr++, *session, packets, channel_data, std::chrono::steady_clock::now())) {
        BOOST_LOG(error) << "Could not encode dummy video packet"sv;
        return;
      }

      while (true) {
        if (shutdown_event->peek() || !images->running() || (reinit_event.peek())) {
          return;
        } else {
          std::this_thread::sleep_for(300ms);
        }
      }
    }

    bool missing_frame_timestamp_warning_logged = false;
    std::optional<stream_stats::capture_source_t> reported_source;
    accepted_capture_t accepted_capture;
    // Only a PyroWave session records a route into it. Each display's publication starts it over.
    std::string reported_pyrowave_route;
    // Published from the loop until it lands, so a session registered after the display opened,
    // and one that joined a display another session opened, both carry it.
    auto capture_backend = capture_backend_publication(config, disp->capture_route);
    auto fps_window_start = std::chrono::steady_clock::now();
    int fps_window_frames = 0;
    double measured_fps = 0.0;
    std::uint64_t frames_encoded = 0;
    std::uint64_t duplicate_frames = 0;
    std::uint64_t dropped_frames = 0;
    std::uint64_t frames_with_age = 0;
    std::uint64_t jitter_samples = 0;
    double accumulated_frame_age_ms = 0.0;
    double accumulated_jitter_ms = 0.0;
    std::optional<std::chrono::steady_clock::time_point> last_source_frame_timestamp;
    const double encode_target_fps = av_q2d(encoding_framerate_to_rational(config));
    const double target_frame_interval_ms = encode_target_fps > 0.0 ? 1000.0 / encode_target_fps : 0.0;
    int applied_adaptive_bitrate = config.bitrate;
    // Codec time spent in convert() for the frame about to be encoded. Only PyroWave encodes there.
    double codec_time_in_convert_ms = 0.0;
    // Source-time pacing: the VALUE provenance of the image this encoder session's surface now holds
    // (its last conversion), so a recovery or liveness re-encode of it is judged by ITS epoch's live
    // authority. Empty for the dummy surface. Holds no lease and grants nothing by itself.
    std::optional<platf::image_provenance_t> surface_provenance;

    while (true) {
      // Break out of the encoding loop if any of the following are true:
      // a) The stream is ending
      // b) Sunshine is quitting
      // c) The capture side is waiting to reinit and we've encoded at least one frame
      //
      // If we have to reinit before we have received any captured frames, we will encode
      // the blank dummy frame just to let Moonlight know that we're alive.
      if (shutdown_event->peek() || !images->running() || (reinit_event.peek() && frame_nr > 1)) {
        break;
      }

      publish_capture_backend(capture_backend, reported_source, &reported_pyrowave_route);

      bool requested_idr_frame = false;

      while (invalidate_ref_frames_events->peek()) {
        if (auto frames = invalidate_ref_frames_events->pop(0ms)) {
          if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("ref_invalidation_request", *session)
            .i("first_frame", frames->first).i("last_frame", frames->second).s("origin", "mail"));
          session->invalidate_ref_frames(frames->first, frames->second);
        }
      }

      if (idr_events->peek()) {
        requested_idr_frame = true;
        idr_events->pop();
        if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("idr_request", *session).s("origin", "mail_observed"));
      }

      if (requested_idr_frame) {
        session->request_idr_frame();
        // Latched until a successfully submitted frame carries it.
        if (pacing) pacing->idr_pending = true;
      }

      std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
      bool reused_previous_frame = true;
      // Source-time pacing: what this iteration would emit, committed only after a successful encode.
      bool source_mode = pacing && !pacing->generation.latched();
      std::optional<vrr_pacing::candidate_t> pacing_candidate;
      std::optional<platf::image_provenance_t> source_provenance;
      const bool want_recovery = requested_idr_frame || (pacing && pacing->idr_pending);

      // Encode at a minimum FPS to avoid image quality issues with static content
      if (!want_recovery || images->peek()) {
        if (auto img = images->pop(max_frametime)) {
          auto frame = make_frame(std::move(img));

          frame_timestamp = frame.timestamp;
          if (!frame_timestamp) {
            if (!missing_frame_timestamp_warning_logged) {
              BOOST_LOG(warning) << "Encoder received image without frame timestamp; substituting steady_clock::now()"sv;
              missing_frame_timestamp_warning_logged = true;
            }
            frame_timestamp = std::chrono::steady_clock::now();
          }

          auto current_timestamp = *frame_timestamp;
          if (source_mode) {
            // Never the fixed grid: the frame's own mapped source time, or a named refusal.
            const auto result = frame.provenance.source_time.result;
            if (result == vrr_clock::source_time_e::lease_not_current) {
              const auto before = pacing->generation.mode();
              pacing->generation.latch();
              observe("image_receipt", "lease_loss_latch", before, pacing, &frame.provenance, vrr_clock::name(result));
              record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_e::authority_lost, &frame.provenance);
              continue;
            }
            if (receipt_route_unproven(result) && pacing->generation.mode() == vrr_pacing::mode_e::waiting) {
              // No source frame was paced and this epoch can never map: this encoder session paces
              // exactly as before, starting with this frame. A later display open is judged afresh.
              record_source_pacing_event(config, vrr_pacing::mode_e::unsupported, vrr_pacing::event_e::unsupported_route, &frame.provenance);
              observe("image_receipt", "detach_without_latch", pacing->generation.mode(), nullptr, &frame.provenance, vrr_clock::name(result));
              disable_source_submissions(*session);
              pacing = nullptr;
              source_mode = false;
            } else if (receipt_route_unproven(result)) {
              // Source frames were already paced and this epoch can never map: keep their order,
              // as a latched fallback, rather than dropping every frame to the liveness floor.
              const auto before = pacing->generation.mode();
              pacing->generation.latch();
              observe("image_receipt", "route_loss_latch", before, pacing, &frame.provenance, vrr_clock::name(result));
              record_source_pacing_event(config, vrr_pacing::mode_e::unsupported, vrr_pacing::event_e::unsupported_route, &frame.provenance);
              continue;
            }
          }
          if (source_mode) {
            const auto now_ns = steady_ns_of(std::chrono::steady_clock::now());
            const auto precheck = now_ns ? pacing->generation.precheck_source(source_frame_of(frame.provenance), *now_ns) :
                                           vrr_pacing::decision_t {std::nullopt, vrr_pacing::event_e::source_stale};
            if (!precheck.candidate) {
              observe("pre_conversion", "refused", pacing->generation.mode(), pacing, &frame.provenance, vrr_pacing::name(precheck.event));
              record_source_pacing_event(config, pacing->generation.mode(), precheck.event, &frame.provenance);
              continue;
            }
            pacing_candidate = precheck.candidate;
            source_provenance = frame.provenance;
          }
          const auto pacing_decision = source_mode ? frame_timestamp_decision_t {true, current_timestamp} :
                                                     frame_timestamp_pacer.evaluate(current_timestamp);
          if (!pacing_decision.should_encode) {
            observe("legacy_timestamp_pacer", "refused", pacing_state ? pacing_state->generation.mode() : vrr_pacing::mode_e::unsupported, pacing, &frame.provenance);
            dropped_frames++;
            continue;
          }

          reused_previous_frame = false;

          if (!source_mode && last_source_frame_timestamp && target_frame_interval_ms > 0.0) {
            const auto actual_interval_ms = std::chrono::duration<double, std::milli>(
              current_timestamp - *last_source_frame_timestamp
            ).count();
            accumulated_jitter_ms += std::abs(actual_interval_ms - target_frame_interval_ms);
            jitter_samples++;
          }
          last_source_frame_timestamp = current_timestamp;

#ifdef __linux__
          if (auto *av_session = dynamic_cast<avcodec_encode_session_t *>(session.get());
              av_session &&
              av_session->conversion_request.target_residency == platf::frame_residency_e::gpu &&
              frame.source_metadata.transport != platf::frame_transport_e::dmabuf &&
              labwc_gpu_native_override_active()) {
            BOOST_LOG(warning)
              << "GPU-native encode session received non-DMA-BUF frame; rebuilding encoder session to match the active capture path"sv;
            break;
          }
#endif

#ifdef POLARIS_BUILD_PYROWAVE
          const auto convert_started = std::chrono::steady_clock::now();
#endif
          if (const auto converted = session->convert_captured_frame(frame, frame_nr); converted) {
            if (vrr_trace::enabled()) {
              auto e = trace_encoder_event("conversion_failed", *session).i("result", converted);
              trace_image_fields(e, frame.provenance); vrr_trace::record(e);
            }
            invalidate_live_probe_reuse();
            BOOST_LOG(error) << "Could not convert image"sv;
#ifdef __linux__
            if (handle_linux_gpu_native_conversion_failure(frame)) {
              reinit_request_event.raise(true);
            }
#endif
            if (converted == convert_session_is_over) {
              // Breaking out of this loop is what the host answers by building the session again,
              // which is right for a frame that arrived wrong and wrong for a session that cannot
              // read any frame capture will produce. End the stream instead, after the route
              // handler above has had its say, so a retired GPU-native route is still retired, and
              // tell the client why, so it does not reconnect into the same refusal.
              end_stream_encoder_cannot_serve(mail);
            }
            break;
          }
          trace_surface(*session, &frame.provenance, source_mode ? "source" : "legacy_or_fallback");

#ifdef POLARIS_BUILD_PYROWAVE
          // PyroWave encodes inside convert(), where it is handed the frame, so that time is the codec's
          // and belongs in the encode time the stream stats report, beside the repeat encodes below.
          if (config.videoFormat == VIDEO_FORMAT_PYROWAVE) {
            codec_time_in_convert_ms = std::chrono::duration<double, std::milli>(
              std::chrono::steady_clock::now() - convert_started
            ).count();
          }
#endif
#ifdef POLARIS_TESTS
          if (after_convert_test_hook) (*after_convert_test_hook)();
#endif
          if (pacing) surface_provenance = source_mode ? std::optional {frame.provenance} : std::nullopt;
          record_capture_source(config, frame, reported_source);
          accepted_capture.record(config, frame.provenance);
#ifdef POLARIS_BUILD_PYROWAVE
          record_pyrowave_route(config, *session, reported_pyrowave_route);
#endif
          *frame_timestamp = pacing_decision.timestamp;
        } else if (!images->running()) {
          break;
        }
      }

      // Capture waits and conversion may span shutdown or display reinit.
      // Keep the early check too, so a stopped stream never begins another wait.
      if (shutdown_event->peek() || !images->running() || (reinit_event.peek() && frame_nr > 1)) {
        break;
      }
      // No new image was accepted this iteration: retry an accepted observation the stats refused
      // before this session registered. The repeat itself is never recorded.
      if (reused_previous_frame) accepted_capture.retry(config);

      bool submission_proven = false;
      if (pacing) {
        const auto now_ns = steady_ns_of(std::chrono::steady_clock::now());
        if (!now_ns) {
          observe("post_conversion_clock", "refused", pacing->generation.mode(), pacing, nullptr, "steady_unrepresentable");
          record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_e::source_stale);
          continue;
        }
        if (pacing_candidate) {
          // The post-conversion authority gate: this frame's own epoch must still be open, of this
          // generation, with the very proof the frame carries, under its exact snapshot lease, NOW.
          const auto authority = vrr_clock::check_epoch_authority(
            source_provenance->capture_epoch_id,
            config.capture_generation.generation_id,
            source_provenance->clock_proof.get()
          );
          if (authority != vrr_clock::authority_e::current ||
              source_provenance->capture_generation_id != config.capture_generation.generation_id) {
            const auto before = pacing->generation.mode();
            pacing->generation.latch();
            observe("post_conversion_authority", "refused_latch_surface_retained", before, pacing, &*source_provenance, "authority_lost", static_cast<int>(authority));
            record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_e::authority_lost, &*source_provenance);
            continue;
          }
          observe("post_conversion_authority", "passed", pacing->generation.mode(), pacing, &*source_provenance, "authority_current", static_cast<int>(authority));
          // Conversion can block: judge freshness, order and the ceiling again, now.
          const auto recheck = pacing->generation.precheck_source(source_frame_of(*source_provenance), *now_ns);
          if (!recheck.candidate) {
            observe("post_conversion_recheck", "refused_surface_retained", pacing->generation.mode(), pacing, &*source_provenance, vrr_pacing::name(recheck.event));
            record_source_pacing_event(config, pacing->generation.mode(), recheck.event, &*source_provenance);
            continue;
          }
          pacing_candidate = recheck.candidate;
        } else if (source_mode) {
          // No new source frame: routine repeats are suppressed; IDR recovery, initial readiness and
          // the bounded liveness floor are labelled emissions at the current time.
          const auto wait = pacing->generation.on_wait(*now_ns, pacing->idr_pending);
          if (!wait.candidate) {
            observe("on_wait", "refused", pacing->generation.mode(), pacing, nullptr, vrr_pacing::name(wait.event));
            record_source_pacing_event(config, pacing->generation.mode(), wait.event);
            // A held IDR skips the blocking pop: back off briefly while the rate budget refills.
            if (pacing->idr_pending) std::this_thread::sleep_for(1ms);
            continue;
          }
          if (wait.candidate->kind != vrr_pacing::kind_e::readiness && surface_provenance) {
            // A re-encode of a source frame's surface is judged by that frame's own epoch, now. Lost
            // while idle: latch, even with no new capture; nothing here can re-promote it.
            const auto authority = vrr_clock::check_epoch_authority(
              surface_provenance->capture_epoch_id,
              config.capture_generation.generation_id,
              surface_provenance->clock_proof.get()
            );
            if (authority != vrr_clock::authority_e::current ||
                surface_provenance->capture_generation_id != config.capture_generation.generation_id) {
              const auto before = pacing->generation.mode();
              pacing->generation.latch();
              observe("repeat_authority", "refused_latch", before, pacing, &*surface_provenance, "authority_lost", static_cast<int>(authority));
              record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_e::authority_lost);
              continue;
            }
            observe("repeat_authority", "passed", pacing->generation.mode(), pacing, &*surface_provenance, "authority_current", static_cast<int>(authority));
            submission_proven = true;
          }
          pacing_candidate = wait.candidate;
        } else {
          // Latched fallback: the legacy frame or repeat, kept in emission order and bounded.
          const auto legacy_ns = frame_timestamp ? steady_ns_of(*frame_timestamp) : std::nullopt;
          const auto ordered = pacing->generation.fallback_emission(legacy_ns, *now_ns);
          if (!ordered.candidate) {
            observe("fallback_emission", reused_previous_frame ? "reused_surface_refused" : "new_surface_refused", pacing->generation.mode(), pacing, nullptr, vrr_pacing::name(ordered.event));
            continue;
          }
          pacing_candidate = ordered.candidate;
        }
        frame_timestamp = steady_at_ns(pacing_candidate->emit_ns);
        // Only a source frame, or a re-encode of a source frame's surface under its current authority,
        // is an effective source-time submission. Readiness and dummy surfaces never claim it.
        if (pacing_candidate->kind == vrr_pacing::kind_e::source) submission_proven = source_mode;
        mark_next_source_submission(*session, submission_proven);
      }

      {
        auto encode_start = std::chrono::steady_clock::now();
        if (vrr_trace::enabled()) {
          auto e = trace_encoder_event("submission_intent", *session).i("pts", frame_nr).u("reused_surface", reused_previous_frame)
            .u("source_mode", source_mode).u("submission_proven", submission_proven).u("idr_mail_this_iteration", requested_idr_frame)
            .u("idr_pending", pacing && pacing->idr_pending).s("loop_branch", pacing ? (source_mode ? "source_pacing" : "latched_fallback") : "legacy");
          if (pacing_candidate) e.i("candidate_kind", static_cast<int>(pacing_candidate->kind)).i("candidate_emit_ns", pacing_candidate->emit_ns);
          else e.n("candidate_kind").n("candidate_emit_ns");
          vrr_trace::record(e);
        }
        if (frame_timestamp) {
          accumulated_frame_age_ms += std::chrono::duration<double, std::milli>(
            encode_start - *frame_timestamp
          ).count();
          frames_with_age++;
        }
        if (encode(frame_nr++, *session, packets, channel_data, frame_timestamp)) {
          BOOST_LOG(error) << "Could not encode video packet"sv;
          break;
        }
        if (pacing && pacing_candidate) {
          // Spent only now that the encoder took the frame.
          const auto handoff_ns = steady_ns_of(encode_start).value_or(pacing_candidate->emit_ns);
          const auto before = pacing->generation.mode();
          pacing->generation.commit(*pacing_candidate, handoff_ns);
          if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("generation_commit", *session).u("submission", session->trace_submission)
            .i("candidate_kind", static_cast<int>(pacing_candidate->kind)).i("emit_ns", pacing_candidate->emit_ns)
            .i("handoff_ns", handoff_ns).s("mode_before", vrr_pacing::name(before)).s("mode_after", vrr_pacing::name(pacing->generation.mode()))
            .u("reused_surface", reused_previous_frame).u("idr_pending_cleared", pacing->idr_pending));
          pacing->idr_pending = false;
          if (source_mode && pacing_candidate->kind == vrr_pacing::kind_e::source) {
            // Source-relative cadence: how far the encode handoff interval strayed from the source's.
            if (pacing->last_source_ns && pacing->last_handoff_ns) {
              const auto source_interval = pacing_candidate->emit_ns - *pacing->last_source_ns;
              const auto handoff_interval = handoff_ns - *pacing->last_handoff_ns;
              accumulated_jitter_ms += std::abs(static_cast<double>(handoff_interval - source_interval)) / 1'000'000.0;
              jitter_samples++;
            }
            pacing->last_source_ns = pacing_candidate->emit_ns;
            pacing->last_handoff_ns = handoff_ns;
            record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_e::accepted_source,
                                       &*source_provenance, pacing_candidate->emit_ns);
          } else if (source_mode) {
            record_source_pacing_event(config, pacing->generation.mode(), vrr_pacing::event_of(pacing_candidate->kind));
          }
        }
        auto encode_end = std::chrono::steady_clock::now();
        const double codec_time_in_convert = std::exchange(codec_time_in_convert_ms, 0.0);
        auto encode_duration = std::chrono::duration<double, std::milli>(encode_end - encode_start).count() +
                               codec_time_in_convert;
        // Live Tuning answers a slow encode by cutting bitrate. PyroWave's time in convert() is colour
        // conversion and a wavelet transform, which take as long at any bitrate, so a cut would soften
        // the picture and give the encoder nothing back. The stats report it; Live Tuning is not handed it.
        const double bitrate_relievable_encode_ms = encode_duration - codec_time_in_convert;
        frames_encoded++;
        if (reused_previous_frame || !frame_timestamp.has_value()) {
          duplicate_frames++;
        }

        // The encoded frame has already been submitted. Apply pending targets for frame_nr,
        // the next frame, without waiting for the statistics cadence. A target produced by the
        // health update below is picked up after the next successful encode.
        const auto bitrate_update = bitrate::apply_after_encode(
          adaptive_bitrate::get_live_bitrate_request(), *session, applied_adaptive_bitrate, frame_nr,
          vrr_trace::enabled(), [&](const auto &before, const auto &request, int encoder_before,
                                    const char *result, std::optional<int> backend) {
            vrr_trace::record_bitrate_update(trace_encoder_event("bitrate_update", *session), before,
              request.target_bitrate_kbps, request.revision, encoder_before, result, backend);
          });
        if (bitrate_update.result == bitrate::result_e::recreate_session) {
          BOOST_LOG(info) << "Recreating the encoder session to apply bitrate "sv
                          << bitrate_update.target_bitrate_kbps << " kbps"sv;
          config.bitrate = bitrate_update.target_bitrate_kbps;
          bitrate_session_recreation_pending = true;
          return;
        }
        if (bitrate_update.result == bitrate::result_e::rejected) {
          BOOST_LOG(warning) << "Encoder rejected a runtime bitrate update; disabling live adaptive bitrate for this session"sv;
        }

        // Update stream stats periodically (every ~30 frames to avoid lock contention)
        // Track all frames for FPS calculation (outside the % 30 gate)
        {
          fps_window_frames++;
          auto now = std::chrono::steady_clock::now();
          auto window_elapsed = std::chrono::duration<double>(now - fps_window_start).count();
          if (window_elapsed >= 1.0) {
            measured_fps = fps_window_frames / window_elapsed;
            fps_window_frames = 0;
            fps_window_start = now;
          }

        if (frame_nr % 30 == 0) {
          double target_fps = av_q2d(encoding_framerate_to_rational(config));
          double current_fps = (measured_fps > 0) ? measured_fps : target_fps;
          // Clamp to reasonable range
          if (current_fps <= 0 || current_fps > target_fps * 1.5) {
            current_fps = target_fps;
          }

          const double duplicate_frame_ratio =
            frames_encoded > 0 ? static_cast<double>(duplicate_frames) / static_cast<double>(frames_encoded) : 0.0;
          const double dropped_frame_ratio =
            (frames_encoded + dropped_frames) > 0 ?
              static_cast<double>(dropped_frames) / static_cast<double>(frames_encoded + dropped_frames) :
              0.0;
          const double avg_frame_age_ms =
            frames_with_age > 0 ? accumulated_frame_age_ms / static_cast<double>(frames_with_age) : 0.0;
          const double frame_jitter_ms =
            jitter_samples > 0 ? accumulated_jitter_ms / static_cast<double>(jitter_samples) : 0.0;
          const double fps_ratio =
            target_fps > 0.0 && current_fps > 0.0 ? std::clamp(current_fps / target_fps, 0.0, 1.5) : 0.0;

          // Linearize only a transition in deterministic video policy before
          // adaptive feedback or hot-stat publication. Repeated samples in the
          // same class must not expire a human-clickable Auto Fix every frame.
          // A source-paced session's jitter is the encode handoff's deviation from the source's own
          // intervals, never from the negotiated ceiling. Until two committed source frames exist it
          // is unavailable, which is said explicitly rather than reported as a healthy zero.
          const bool source_cadence_available = source_mode && pacing->generation.mode() == vrr_pacing::mode_e::source_time &&
                                                jitter_samples >= 2;
          if (pacing) {
            // A latched fallback of an opted-in generation clears its own source label.
            stream_stats::note_doctor_video_policy_sample(
              target_fps,
              current_fps,
              duplicate_frame_ratio,
              dropped_frame_ratio,
              avg_frame_age_ms,
              frame_jitter_ms,
              encode_duration,
              config.session_generation,
              source_mode,
              source_mode ? source_cadence_available : true
            );
          } else {
            stream_stats::note_doctor_video_policy_sample(
              target_fps,
              current_fps,
              duplicate_frame_ratio,
              dropped_frame_ratio,
              avg_frame_age_ms,
              frame_jitter_ms,
              encode_duration
            );
          }

          // Variable game FPS, intentional ceiling refusals and suppressed repeats are not pressure: a
          // source-paced session hands the controller neutral cadence inputs, but its measured encode
          // time and frame age as observed, so real encoder pressure still lowers bitrate.
          if (adaptive_bitrate::is_enabled() && source_mode) {
            const auto inputs = vrr_pacing::source_health_inputs(
              dropped_frame_ratio,
              source_cadence_available ? std::optional {frame_jitter_ms} : std::nullopt,
              bitrate_relievable_encode_ms,
              avg_frame_age_ms
            );
            adaptive_bitrate::update_stream_health(
              inputs.fps_ratio,
              inputs.dropped_frame_ratio,
              inputs.duplicate_frame_ratio,
              inputs.frame_jitter_ms,
              inputs.encode_time_ms,
              inputs.avg_frame_age_ms,
              target_fps
            );
          } else if (adaptive_bitrate::is_enabled()) {
            adaptive_bitrate::update_stream_health(
              fps_ratio,
              dropped_frame_ratio,
              duplicate_frame_ratio,
              frame_jitter_ms,
              bitrate_relievable_encode_ms,
              avg_frame_age_ms,
              target_fps
            );
          }

          const int effective_bitrate = applied_adaptive_bitrate;

#ifdef POLARIS_BUILD_PYROWAVE
          record_pyrowave_ceiling_frames(config, *session);
#endif
          if (!source_mode || source_cadence_available) {
            stream_stats::update_frame_delivery(
              duplicate_frame_ratio,
              dropped_frame_ratio,
              avg_frame_age_ms,
              frame_jitter_ms
            );
          }

          stream_stats::update_video_stats(
            current_fps,
            effective_bitrate,
            encode_duration,
            config.videoFormat == VIDEO_FORMAT_PYROWAVE ? "pyrowave" :
              config.videoFormat == 2 ? "av1" :
              config.videoFormat == 1 ? "hevc" : "h264",
            config.width,
            config.height,
            encoder.name,
            config.session_generation
          );
        }
        } // end fps tracking scope
      }

      session->request_normal_frame();
    }
  }

  input::touch_port_t make_port(const platf::display_t *display, const config_t &config) {
    auto port = display->scaled_screen_width > 0 && display->scaled_screen_height > 0 ?
                  // The screen is fitted into the frame, and the frame into the stream.
                  input::make_touch_port_in_frame(
                    display->scaled_screen_width,
                    display->scaled_screen_height,
                    display->width,
                    display->height,
                    config.width,
                    config.height
                  ) :
                  // Input maps onto the screen in the desktop's units, which a rotated or scaled
                  // output does not share with its frame.
                  input::make_touch_port(
                    display->screen_on_desktop(),
                    display->env_width,
                    display->env_height,
                    config.width,
                    config.height
                  );
    port.compositor_touch_turn = display->compositor_touch_turn;
    return port;
  }

  std::optional<std::string> pyrowave_announce_refusal(const config_t &config, bool can_encode,
                                                      bool can_hdr, pyrowave_availability::sdr_source_e sdr_source) {
    if (!can_encode) {
      return "The client requested PyroWave, which this host cannot run"s;
    }

    // One dynamic range or the other, and only HDR10 where this host can carry it. The bit in
    // ServerCodecModeSupport is what a client reads to know, because the range is asked for at launch
    // over HTTP, before any of this. A client that asks for HDR anyway either ignored that bit or lost
    // a race with a host that stopped offering it, and both want an answer rather than an SDR picture
    // with HDR metadata bolted on.
    if (config.dynamicRange != 0 && config.dynamicRange != 1) {
      return "PyroWave knows two dynamic ranges, yet the client asked for "s +
             std::to_string(config.dynamicRange);
    }
    if (config.dynamicRange == 1 && sdr_source != pyrowave_availability::sdr_source_e::none) {
      return std::string {pyrowave_availability::sdr_source_message(sdr_source)};
    }
    if (config.dynamicRange == 1 && !can_hdr) {
      return "The client asked for PyroWave in HDR, which needs the GPU input path this host does not have"s;
    }

    // Full range either way, because that is what the codec's own colour conversion produces and there
    // is no setting for it. Bit 0 of the colour mode is the range.
    //
    // The colourspace bits above it only matter for SDR, where they have to say Rec. 709, which with
    // the range bit makes 3. For HDR they are ignored on purpose: Polaris derives BT.2020 PQ from the
    // dynamic range rather than from this field, so a client sending either 709 or 2020 alongside an
    // HDR request gets the same stream, and refusing one of them would be refusing over a field
    // nothing reads.
    const bool full_range = (config.encoderCscMode & 0x1) != 0;
    const auto requested_colourspace = config.encoderCscMode >> 1;
    const bool colourspace_ok = config.dynamicRange == 1
                                  ? (requested_colourspace == 1 || requested_colourspace == 2)
                                  : requested_colourspace == 1;
    if (!full_range || !colourspace_ok) {
      return "PyroWave carries full range "s + (config.dynamicRange == 1 ? "BT.2020 PQ"s : "Rec. 709"s) +
             ", yet the client asked for colour mode "s + std::to_string(config.encoderCscMode);
    }

    // 4:2:0 has no half chroma sample, and an odd extent would make the encoder round to even while
    // the client's decoder kept the size it asked for. The two then disagree about every frame's
    // sequence header, and the decoder drops the lot with a line about the dimensions.
    if (config.width <= 0 || config.height <= 0 || (config.width & 1) || (config.height & 1)) {
      return "PyroWave needs an even stream size, yet the client asked for "s +
             std::to_string(config.width) + 'x' + std::to_string(config.height);
    }

    return std::nullopt;
  }

#if defined(__linux__) && !defined(__ANDROID__)
  // Own the same converter and CUDA allocation the FFmpeg path uses. Only the
  // encoder changes: native NVENC can acknowledge a bitrate update in place.
  class cuda_nvenc_encode_device_t final: public platf::nvenc_encode_device_t {
  public:
    explicit cuda_nvenc_encode_device_t(std::unique_ptr<platf::avcodec_encode_device_t> input,
                                       bool attribute_open = false):
        converter(std::move(input)),
        attribute_open(attribute_open) {
    }

    ~cuda_nvenc_encode_device_t() override {
      native.reset();
      nvenc = nullptr;
    }

    bool init_encoder(const config_t &config, const sunshine_colorspace_t &space) override {
      if (native) return true; // The factory initializes once, before selecting this device.
      auto context = cuda_init_avcodec_hardware_input_buffer(converter.get());
      if (context.has_right()) return false;
      hw_device = std::move(context.left());
      hw_frames.reset(av_hwframe_ctx_alloc(hw_device.get()));
      if (!hw_frames) return false;
      auto *frames = reinterpret_cast<AVHWFramesContext *>(hw_frames->data);
      frames->format = AV_PIX_FMT_CUDA;
      frames->sw_format = AV_PIX_FMT_NV12;
      frames->width = config.width;
      frames->height = config.height;
      frames->initial_pool_size = 0;
      converter->init_hwframes(frames);
      if (frames->format != AV_PIX_FMT_CUDA || frames->sw_format != AV_PIX_FMT_NV12 ||
          av_hwframe_ctx_init(hw_frames.get()) < 0) return false;

      auto *frame = av_frame_alloc();
      if (!frame) return false;
      // set_frame takes ownership, including on failure, just as on the avcodec path.
      if (converter->set_frame(frame, hw_frames.get())) return false;
      converter->colorspace = space;
      converter->apply_colorspace();
      frame = converter->frame;
      if (!frame || frame->format != AV_PIX_FMT_CUDA ||
          frame->width != config.width || frame->height != config.height ||
          !nvenc::contiguous_nv12_layout(
            reinterpret_cast<std::uintptr_t>(frame->data[0]),
            reinterpret_cast<std::uintptr_t>(frame->data[1]),
            frame->linesize[0], frame->linesize[1], frame->width, frame->height)) return false;

      auto *device_context = reinterpret_cast<AVHWDeviceContext *>(hw_device->data);
      auto *cuda_context = static_cast<AVCUDADeviceContext *>(device_context->hwctx);
      if (!cuda_context || !cuda_context->cuda_ctx) return false;
      auto candidate = std::make_unique<nvenc::nvenc_cuda>(
        cuda_context->cuda_ctx, frame->data[0], frame->linesize[0]);
      // The native CUDA device opens before encode_run's runtime-support
      // publication. Capture only an already matching sole-session target;
      // this read does not change the rate or borrow a later encoder ACK.
      const auto opening_origin = attribute_open ? bitrate_application_origin(
        adaptive_bitrate::get_encoder_open_request(config.session_generation, config.bitrate)) : std::nullopt;
      if (!candidate->create_encoder(config::video.nv, config,
                                    nvenc::nvenc_colorspace_from_sunshine_colorspace(space),
                                    NV_ENC_BUFFER_FORMAT_NV12, opening_origin)) return false;
      native = std::move(candidate);
      nvenc = native.get();
      return true;
    }

    int convert(platf::img_t &image) override {
      return converter->convert(image);
    }

    platf::mem_type_e native_output_device_type() const override {
      return converter->native_output_device_type();
    }

    void *native_output_resource() const override {
      return converter->native_output_resource();
    }

    int native_output_fd() const override {
      return converter->native_output_fd();
    }

  private:
    // Reverse destruction order unregisters NVENC before the frame/context go away.
    avcodec_buffer_t hw_device;
    avcodec_buffer_t hw_frames;
    std::unique_ptr<platf::avcodec_encode_device_t> converter;
    std::unique_ptr<nvenc::nvenc_cuda> native;
    const bool attribute_open;
  };

  void try_native_cuda_fec_device(std::unique_ptr<platf::encode_device_t> &result,
                                 platf::display_t &display, const encoder_t &encoder, const config_t &config,
                                 const sunshine_colorspace_t &colorspace, bool attribute_open) {
    auto *input = dynamic_cast<platf::avcodec_encode_device_t *>(result.get());
    const auto *formats = dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get());
    if (encoder_probe_in_progress || !config.client_media_feedback_expected ||
        encoder.name != "nvenc" || !input || !input->data ||
        !formats || formats->avcodec_base_dev_type != AV_HWDEVICE_TYPE_CUDA ||
        config.dynamicRange != 0 || config.chromaSamplingType != 0 || colorspace.bit_depth != 8 ||
        (config.videoFormat != 0 && config.videoFormat != 1) ||
        config::video.nv.split_encode_mode != nvenc::nvenc_split_encode_mode::disabled) return;
    const auto state = adaptive_bitrate::get_state();
    if (!config.session_generation || state.session_generation != config.session_generation ||
        !state.session_exclusive || !state.configured_enabled || !state.fec_budget_available) return;

    const bool prefer_8bit = input->prefer_8bit_encode;
    auto candidate = std::make_unique<cuda_nvenc_encode_device_t>(
      boost::dynamic_pointer_cast<platf::avcodec_encode_device_t>(std::move(result)), attribute_open);
    candidate->colorspace = colorspace;
    candidate->prefer_8bit_encode = prefer_8bit;
    if (candidate->init_encoder(config, colorspace)) {
      BOOST_LOG(info) << "Using native CUDA NVENC for in-place FEC allocation changes";
      result = std::move(candidate);
    } else {
      BOOST_LOG(info) << "Native CUDA NVENC unavailable for this stream; retaining FFmpeg with fixed FEC";
      // set_frame may have registered GL/CUDA or Vulkan resources. Those
      // converters are single-initialization objects: destroy the attempted
      // one before asking the same display for a fresh FFmpeg converter.
      candidate.reset();
      result = display.make_avcodec_encode_device(platf::pix_fmt_e::nv12);
      if (auto *fallback = dynamic_cast<platf::avcodec_encode_device_t *>(result.get());
          fallback && !fallback->data && labwc_gpu_native_override_active()) {
        auto direct = make_direct_linux_gpu_native_encode_device(encoder, config);
        if (direct && direct->data) result = std::move(direct);
      }
      if (result) result->prefer_8bit_encode = prefer_8bit;
      else BOOST_LOG(error) << "Native CUDA NVENC initialization failed and the display could not create a fresh FFmpeg converter";
    }
  }
#endif

  std::unique_ptr<platf::encode_device_t> make_encode_device(platf::display_t &disp, const encoder_t &encoder,
                                                         const config_t &config, bool attribute_native_open = false) {
    std::unique_ptr<platf::encode_device_t> result;

    const auto hdr_probe = probe_display_hdr(disp, config);
    auto colorspace = colorspace_from_client_config(config, hdr_probe.metadata.has_value());

    auto pix_fmt = select_encoder_output_pix_fmt(encoder, config, colorspace);
    if (!pix_fmt) {
      return {};
    }

    {
      auto encoder_name = encoder.codec_from_config(config).name;

      BOOST_LOG(info) << "Creating encoder " << logging::bracket(encoder_name);

      auto color_coding = color_coding_label(colorspace);

      BOOST_LOG(info) << "Color coding: " << color_coding;
      BOOST_LOG(info) << "Color depth: " << colorspace.bit_depth << "-bit";
      BOOST_LOG(info) << "Color range: " << (colorspace.full_range ? "JPEG" : "MPEG");
      BOOST_LOG(info)
        << "HDR decision: client_dynamic_range="sv << config.dynamicRange
        << " display_hdr="sv << (hdr_probe.display_hdr ? "true" : "false")
        << " hdr_metadata_available="sv << (hdr_probe.metadata ? "true" : "false")
        << " stream_hdr_enabled="sv << (colorspace_is_hdr(colorspace) ? "true" : "false");

    }

#ifdef POLARIS_BUILD_PYROWAVE
    if (dynamic_cast<const encoder_platform_formats_pyrowave *>(encoder.platform_formats.get())) {
      // Not asked of the display. PyroWave reads packed BGRA out of host memory, which every
      // capture backend already produces, so there is no backend specific device to make and
      // nothing for one to hold. That changes when a dmabuf can reach the codec's own device.
      auto device = std::make_unique<platf::pyrowave_encode_device_t>();
      device->colorspace = colorspace;
      return device;
    }
#endif
    if (dynamic_cast<const encoder_platform_formats_avcodec *>(encoder.platform_formats.get())) {
      result = disp.make_avcodec_encode_device(*pix_fmt);
      // Portal SHM CUDA is NV12-only: prefer GPU 8-bit over software 10-bit.
      // 8-bit NV12 when: SHM path cannot do 10-bit GPU frames, OR stream is non-HDR
      // (client 10-bit SDR still sets dynamicRange=1 → portal DmaBuf was encoding p010 ~8ms).
      // If the capture path is 8-bit-only but colorspace is still HDR PQ, demote to
      // full SDR — bit_depth=8 alone still attaches Rec.2020+PQ metadata and the
      // client shows dark/red "HDR garbage" over SDR pixels.
      // Capability probes must exercise the requested 10-bit path. Applying
      // the live-session SDR optimization here turns the HEVC Main10 probe
      // into Main10-over-NV12 (or, if the profile follows NV12, a false-positive
      // 8-bit "HDR" probe). Let a genuinely unsupported P010 path fail the
      // trial encode and be recorded as unsupported instead.
      if (result && !encoder_probe_in_progress) {
        if (result->prefer_8bit_encode && colorspace_is_hdr(colorspace)) {
          // Probe / host-portal SHM paths demote often; gamescope_stream still gets real
          // 10-bit later via dmabuf — keep that path at info to avoid session spam.
          const bool gamescope_stream =
            config::video.linux_display.stream_mode == "gamescope_stream";
          if (gamescope_stream) {
            BOOST_LOG(info)
              << "Forcing SDR colorspace for this encode device: capture path reported "
                 "8-bit-only frames (common during portal probe); gamescope_stream HDR "
                 "may still negotiate 10-bit on the live capture path."sv;
          } else {
            BOOST_LOG(warning)
              << "Forcing SDR colorspace: capture path cannot produce 10-bit HDR frames "
                 "(host portal SHM/MemFd is 8-bit BGRx). Use gamescope_stream for real HDR."sv;
          }
          colorspace = colorspace_from_client_config(config, /*hdr_metadata_available=*/false);
          colorspace.bit_depth = 8;
          if (auto pix8 = select_encoder_output_pix_fmt(encoder, config, colorspace)) {
            result = disp.make_avcodec_encode_device(*pix8);
            if (result) {
              result->prefer_8bit_encode = true;
            }
          }
          BOOST_LOG(info) << "Color coding (after 8-bit capture demote): " << color_coding_label(colorspace);
          BOOST_LOG(info) << "HDR decision (after 8-bit capture demote): stream_hdr_enabled=false";
        } else if (colorspace.bit_depth == 10 &&
                   (result->prefer_8bit_encode || !colorspace_is_hdr(colorspace))) {
          if (result->prefer_8bit_encode) {
            BOOST_LOG(info) << "Using 8-bit NV12 CUDA upload for capture path that cannot do 10-bit GPU frames"sv;
          } else {
            BOOST_LOG(info) << "Using 8-bit NV12 encode for non-HDR stream (avoid p010 cost for 10-bit SDR)"sv;
          }
          colorspace.bit_depth = 8;
          if (auto pix8 = select_encoder_output_pix_fmt(encoder, config, colorspace)) {
            result = disp.make_avcodec_encode_device(*pix8);
            if (result) {
              result->prefer_8bit_encode = true;
            }
          }
        }
      }
    } else if (dynamic_cast<const encoder_platform_formats_nvenc *>(encoder.platform_formats.get())) {
      result = disp.make_nvenc_encode_device(*pix_fmt);
    }

#ifdef __linux__
    if (auto *avcodec_device = dynamic_cast<platf::avcodec_encode_device_t *>(result.get());
        avcodec_device &&
        !avcodec_device->data &&
        labwc_gpu_native_override_active()) {
      auto direct_device = make_direct_linux_gpu_native_encode_device(encoder, config);
      if (direct_device && direct_device->data) {
        BOOST_LOG(info)
          << "Using direct GPU-native avcodec encode device for active windowed cage runtime"sv;
        result = std::move(direct_device);
      }
    }
#if !defined(__ANDROID__)
    try_native_cuda_fec_device(result, disp, encoder, config, colorspace, attribute_native_open);
#endif
#endif

    if (result) {
      result->colorspace = colorspace;
      if (colorspace_is_hdr(colorspace)) {
        result->hdr_metadata = hdr_probe.metadata;
      }
      stream_stats::update_hdr_state(
        hdr_probe.display_hdr,
        hdr_probe.metadata.has_value(),
        colorspace_is_hdr(colorspace),
        std::string {color_coding_label(colorspace)}
      );
      if (!encoder_probe_in_progress && config.dynamicRange > 0 && !colorspace_is_hdr(colorspace)) {
        BOOST_LOG(warning)
          << "Client requested HDR, but Polaris is streaming SDR because the active display or capture path could not produce a usable HDR stream. "
             "Some clients may show black video with working audio; disable HDR on the client or use an HDR-capable display path."sv;
      }
    }

    return result;
  }

  std::optional<sync_session_t> make_synced_session(
    const std::shared_ptr<platf::display_t> &disp,
    const encoder_t &encoder,
    frame_t &frame,
    sync_session_ctx_t &ctx,
    bool &retired_gpu_native_route
  ) {
    sync_session_t encode_session;

    encode_session.ctx = &ctx;

    if (!frame.valid()) {
      BOOST_LOG(error) << "Could not create synced encode session without an initial frame"sv;
      invalidate_live_probe_reuse();
      return std::nullopt;
    }

    auto encode_device = make_encode_device(*disp, encoder, ctx.config);
    if (!encode_device) {
      invalidate_live_probe_reuse();
      return std::nullopt;
    }

    // absolute mouse coordinates require that the dimensions of the screen are known
    ctx.touch_port_events->raise(make_port(disp.get(), ctx.config));

    // Update client with our current HDR display state
    ctx.hdr_events->raise(make_hdr_info(*encode_device));

    auto session = make_encode_session(disp, encoder, ctx.config, frame.width, frame.height, std::move(encode_device));
    if (!session) {
      return std::nullopt;
    }
    trace_encoder_open(*session, ctx.config, std::nullopt, true);

    // Load the initial image to prepare for encoding
    if (session->convert(frame)) {
      invalidate_live_probe_reuse();
      BOOST_LOG(error) << "Could not convert initial image"sv;
#ifdef __linux__
      // A GPU-native route that cannot convert its first frame produces a
      // session that delivers nothing at all, so retire it here rather than
      // leaving the fallback wired only to steady-state conversion failures.
      retired_gpu_native_route =
        handle_linux_gpu_native_conversion_failure(frame) ||
        handle_headless_extcopy_initial_conversion_failure();
#endif
      return std::nullopt;
    }

    trace_surface(*session, &frame.provenance, "synchronized_initial_conversion");
    encode_session.session = std::move(session);
    encode_session.capture_backend = capture_backend_publication(ctx.config, disp->capture_route);
    publish_capture_backend(encode_session.capture_backend, encode_session.reported_source);

    return encode_session;
  }

  /**
   * Retire only the front synchronized session, as the push callback removes one that shut down:
   * its stream is told to stop, then its waiting thread may delete its events. What encode_run_sync
   * returns next: reinit, so captureThreadSync reopens for the session now in front or the one
   * queued; with neither, ok, so the worker ends as it does when its last session leaves.
   */
  encode_e retire_front_sync_session(std::vector<std::unique_ptr<sync_session_ctx_t>> &synced_session_ctxs,
                                     encode_session_ctx_queue_t &encode_session_ctx_queue) {
    auto &ctx = *synced_session_ctxs.front();
    ctx.shutdown_event->raise(true);
    ctx.join_event->raise(true);
    synced_session_ctxs.erase(std::begin(synced_session_ctxs));
    return synced_session_ctxs.empty() && !encode_session_ctx_queue.peek() ? encode_e::ok : encode_e::reinit;
  }

  encode_e encode_run_sync(
    std::vector<std::unique_ptr<sync_session_ctx_t>> &synced_session_ctxs,
    encode_session_ctx_queue_t &encode_session_ctx_queue,
    std::vector<std::string> &display_names,
    int &display_p
  ) {
    // The host wide answer, deliberately: this path serves several sessions from one encoder, and a
    // codec chosen per session asks for parallel encoding instead so it gets a thread of its own.
    const auto &encoder = *chosen_encoder;

    std::shared_ptr<platf::display_t> disp;

    auto switch_display_event = mail::man->event<int>(mail::switch_display);

    if (synced_session_ctxs.empty()) {
      auto ctx = encode_session_ctx_queue.pop();
      if (!ctx) {
        return encode_e::ok;
      }

      synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*ctx)));
    }

    const auto active_generation = synced_session_ctxs.front()->config.capture_generation;
    const auto &exact_display_name = active_generation.exact_display_name;

    while (encode_session_ctx_queue.running()) {
      if (!exact_display_name.empty()) {
        if (switch_display_event->peek() &&
            !display_switch_allowed_for_exact_capture(exact_display_name)) {
          const auto requested_display = *switch_display_event->pop();
          BOOST_LOG(warning) << "Ignoring display switch request ["sv
                             << requested_display << "] while exact display ["sv
                             << exact_display_name << "] is owned"sv;
        }
        {
#ifdef __linux__
          session_media::pending_start_owner_scope_t owner_scope {
            synced_session_ctxs.front()->channel_data.capture_owner_tag()
          };
#endif
          const capture_failure_owner_t owner {synced_session_ctxs.front()->mail, synced_session_ctxs.front()->channel_data};
          if (reset_display(
            disp,
            encoder.platform_formats->dev_type,
            exact_display_name,
            synced_session_ctxs.front()->config,
            &owner
          )) {
            return retire_front_sync_session(synced_session_ctxs, encode_session_ctx_queue);
          }
        }
        if (!disp) {
          BOOST_LOG(error) << "Exact active display ["sv << exact_display_name
                           << "] could not be opened; refusing another output"sv;
          invalidate_live_probe_reuse();
          return encode_e::error;
        }
        break;
      }

      // Refresh display names since a display removal might have caused the reinitialization
      refresh_displays(
        encoder.platform_formats->dev_type,
        display_names,
        display_p,
        &synced_session_ctxs.front()->config
      );

      // Process any pending display switch with the new list of displays
      if (switch_display_event->peek()) {
        const auto requested_display = *switch_display_event->pop();
        if (auto clamped_display = clamp_display_index(requested_display, display_names.size())) {
          display_p = *clamped_display;
        } else {
          BOOST_LOG(warning) << "Ignoring display switch request ["sv
                             << requested_display << "] because no displays are available"sv;
        }
      }

      if (display_p < 0 || display_p >= display_names.size()) {
        BOOST_LOG(error) << "Requested display is unavailable for synchronous capture setup"sv;
        invalidate_live_probe_reuse();
        return encode_e::error;
      }

      // reset_display() will sleep between retries
      {
#ifdef __linux__
        session_media::pending_start_owner_scope_t owner_scope {
          synced_session_ctxs.front()->channel_data.capture_owner_tag()
        };
#endif
        const capture_failure_owner_t owner {synced_session_ctxs.front()->mail, synced_session_ctxs.front()->channel_data};
        if (reset_display(disp, encoder.platform_formats->dev_type, display_names[display_p], synced_session_ctxs.front()->config, &owner)) {
          return retire_front_sync_session(synced_session_ctxs, encode_session_ctx_queue);
        }
      }
      if (disp) {
        break;
      }
    }

    if (!disp) {
      invalidate_live_probe_reuse();
      return encode_e::error;
    }
    // Every return to this function reopened the display, so each call is one epoch.
    auto capture_epoch = open_capture_epoch(*disp, active_generation.generation_id);

    auto img = disp->alloc_img();
    if (!img || disp->dummy_img(img.get())) {
      invalidate_live_probe_reuse();
      return encode_e::error;
    }

    auto initial_frame = make_frame(img);

    std::vector<sync_session_t> synced_sessions;
    for (auto &ctx : synced_session_ctxs) {
      // Source-time pacing is implemented for the parallel encode loop only; say so, then pace as before.
      if (ctx->config.vrr_pacing.eligible()) {
        record_source_pacing_event(ctx->config, vrr_pacing::mode_e::unsupported, vrr_pacing::event_e::unsupported_loop);
      }
      bool retired_gpu_native_route = false;
      auto synced_session = make_synced_session(disp, encoder, initial_frame, *ctx, retired_gpu_native_route);
      if (!synced_session) {
        // Retiring the route already selected SHM for the next attempt, so
        // reinitialize instead of ending the session with no video.
        return retired_gpu_native_route ? encode_e::reinit : encode_e::error;
      }

      synced_sessions.emplace_back(std::move(*synced_session));
    }

    auto ec = platf::capture_e::ok;
    while (encode_session_ctx_queue.running()) {
      auto push_captured_image_callback = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        stamp_new_source_image(capture_epoch, img.get(), frame_captured);
        auto frame = make_frame(std::move(img));

        while (encode_session_ctx_queue.peek()) {
          auto incoming_sync_ctx = encode_session_ctx_queue.pop();
          if (!incoming_sync_ctx) {
            return false;
          }
          if (!capture_generations_match(
                active_generation,
                incoming_sync_ctx->config.capture_generation
              )) {
            BOOST_LOG(error) << "Rejecting synchronized capture context from generation ["sv
                             << incoming_sync_ctx->config.capture_generation.exact_display_name
                             << "/"sv << incoming_sync_ctx->config.capture_generation.stream_mode
                             << "] while generation ["sv << exact_display_name
                             << "/"sv << active_generation.stream_mode << "] is active"sv;
            incoming_sync_ctx->shutdown_event->raise(true);
            incoming_sync_ctx->join_event->raise(true);
            continue;
          }

          synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(*incoming_sync_ctx)));
          if (synced_session_ctxs.back()->config.vrr_pacing.eligible()) {
            record_source_pacing_event(synced_session_ctxs.back()->config, vrr_pacing::mode_e::unsupported,
                                       vrr_pacing::event_e::unsupported_loop);
          }

          bool retired_gpu_native_route = false;
          auto encode_session = make_synced_session(disp, encoder, frame, *synced_session_ctxs.back(), retired_gpu_native_route);
          if (!encode_session) {
            ec = retired_gpu_native_route ? platf::capture_e::reinit : platf::capture_e::error;
            return false;
          }

          synced_sessions.emplace_back(std::move(*encode_session));
        }

        KITTY_WHILE_LOOP(auto pos = std::begin(synced_sessions), pos != std::end(synced_sessions), {
          auto ctx = pos->ctx;
          if (ctx->shutdown_event->peek()) {
            // Let waiting thread know it can delete shutdown_event
            ctx->join_event->raise(true);

            pos = synced_sessions.erase(pos);
            synced_session_ctxs.erase(std::find_if(std::begin(synced_session_ctxs), std::end(synced_session_ctxs), [&ctx_p = ctx](auto &ctx) {
              return ctx.get() == ctx_p;
            }));

            if (synced_sessions.empty()) {
              return false;
            }

            continue;
          }

          if (ctx->idr_events->peek()) {
            if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("idr_request", *pos->session).s("origin", "mail_observed"));
            pos->session->request_idr_frame();
            ctx->idr_events->pop();
          }

          if (frame_captured && frame.valid() && pos->session->convert_captured_frame(frame, ctx->frame_nr)) {
            invalidate_live_probe_reuse();
            BOOST_LOG(error) << "Could not convert image"sv;
#ifdef __linux__
            if (handle_linux_gpu_native_conversion_failure(frame)) {
              ec = platf::capture_e::reinit;
              return false;
            }
#endif
            ctx->shutdown_event->raise(true);

            continue;
          }
          if (frame_captured && frame.valid()) trace_surface(*pos->session, &frame.provenance, "synchronized_legacy");

          std::optional<std::chrono::steady_clock::time_point> frame_timestamp;
          if (frame.valid()) {
            frame_timestamp = frame.timestamp;
          }

          // Conversion can block while shutdown or a display switch arrives.
          if (!encode_session_ctx_queue.running()) return false;
          if (ctx->shutdown_event->peek()) continue;
          if (switch_display_event->peek() && display_switch_allowed_for_exact_capture(exact_display_name)) {
            ec = platf::capture_e::reinit;
            return false;
          }
          // Published first, so the frame this session accepts next is recorded for its display.
          publish_capture_backend(pos->capture_backend, pos->reported_source);
          if (frame_captured) {
            record_capture_source(ctx->config, frame, pos->reported_source);
            if (frame.valid()) pos->accepted_capture.record(ctx->config, frame.provenance);
          } else {
            // A repeat: retry only an accepted observation refused before registration.
            pos->accepted_capture.retry(ctx->config);
          }
          if (vrr_trace::enabled()) vrr_trace::record(trace_encoder_event("submission_intent", *pos->session)
            .i("pts", ctx->frame_nr).u("reused_surface", !(frame_captured && frame.valid())).s("loop_branch", "synchronized_unsupported_loop"));
          if (encode(ctx->frame_nr++, *pos->session, ctx->packets, ctx->channel_data, frame_timestamp)) {
            BOOST_LOG(error) << "Could not encode video packet"sv;
            ctx->shutdown_event->raise(true);

            continue;
          }

          pos->session->request_normal_frame();

          ++pos;
        })

        if (switch_display_event->peek()) {
          if (!display_switch_allowed_for_exact_capture(exact_display_name)) {
            const auto requested_display = *switch_display_event->pop();
            BOOST_LOG(warning) << "Ignoring display switch request ["sv
                               << requested_display << "] while exact display ["sv
                               << exact_display_name << "] is owned"sv;
          } else {
            ec = platf::capture_e::reinit;
            return false;
          }
        }

        return true;
      };

      auto pull_free_image_callback = [&img](std::shared_ptr<platf::img_t> &img_out) -> bool {
        img_out = img;
        // The previous frame was converted and encoded synchronously before this pull; clones and
        // frame views keep their own copies of its provenance.
        reset_pooled_image(*img_out);
        return true;
      };

      const auto capture_config = synced_session_ctxs.front()->config;
      const auto capture_owner = synced_session_ctxs.front()->channel_data.capture_owner_tag();
      const capture_failure_owner_t owner {synced_session_ctxs.front()->mail, synced_session_ctxs.front()->channel_data, [&] {
        return !synced_session_ctxs.empty() && synced_session_ctxs.front()->channel_data.capture_owner_tag() == capture_owner &&
               synced_session_ctxs.front()->config.capture_generation == capture_config.capture_generation;
      }};
      bool owner_ended = false;
      auto status = capture_owned_display(disp, push_captured_image_callback, pull_free_image_callback,
                                           &display_cursor, capture_config, owner, &owner_ended);
      if (owner_ended) {
        invalidate_live_probe_reuse();
        status = retire_front_sync_session(synced_session_ctxs, encode_session_ctx_queue);
      }
      switch (status) {
        case platf::capture_e::reinit:
        case platf::capture_e::error:
          invalidate_live_probe_reuse();
          [[fallthrough]];
        case platf::capture_e::ok:
        case platf::capture_e::timeout:
        case platf::capture_e::interrupted:
          return ec != platf::capture_e::ok ? ec : status;
      }
    }

    return encode_e::ok;
  }

  void captureThreadSync() {
    auto ref = capture_thread_sync.ref();

    std::vector<std::unique_ptr<sync_session_ctx_t>> synced_session_ctxs;

    auto &ctx = ref->encode_session_ctx_queue;
    auto lg = util::fail_guard([&]() {
      ctx.stop();

      for (auto &ctx : synced_session_ctxs) {
        ctx->shutdown_event->raise(true);
        ctx->join_event->raise(true);
      }

      for (auto &ctx : ctx.unsafe()) {
        ctx.shutdown_event->raise(true);
        ctx.join_event->raise(true);
      }
    });

    // Encoding and capture takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    std::vector<std::string> display_names;
    int display_p = -1;
    while (encode_run_sync(synced_session_ctxs, ctx, display_names, display_p) == encode_e::reinit) {}
  }

  /**
   * Build an encode session on the display capture last published, and build it again each time one
   * returns, until the stream is over.
   *
   * A session that returns is built again on whatever display capture has published by then, which
   * is right for a failure that might not repeat and for a display that was opened again. A session
   * that can never be built for this stream, such as a PyroWave session whose client negotiated HDR
   * from a display that is not in HDR, raises the stream's shutdown through
   * end_stream_encoder_cannot_serve() before it returns, and the loop stops there instead of
   * building the same refusal again for as long as the stream lasts.
   *
   * @param capture_ctx The capture thread's display and its reinitialization signals.
   */
  void encode_published_displays(
    int &frame_nr,
    const safe::mail_t &mail,
    const img_event_t &images,
    config_t &config,
    capture_thread_async_ctx_t &capture_ctx,
    const stream_packets::destination_t &channel_data,
    const packet_queue_t &packets
  ) {
    start_vrr_trace();
    auto shutdown_event = mail->event<bool>(mail::shutdown);
    auto touch_port_event = mail->event<input::touch_port_t>(mail::touch_port);
    auto hdr_event = mail->event<hdr_info_t>(mail::hdr);
    unsigned int consecutive_init_failures = 0;

    // This session generation's source-time pacing outlives every encode_run() below, so a display
    // reopen or encoder recreation never resets an emission order or clears a latched fallback.
    std::optional<source_pacing_session_t> pacing_state;
    if (config.vrr_pacing.eligible()) pacing_state.emplace(config);

    while (!shutdown_event->peek() && images->running()) {
      // Wait for the main capture event when the display is being reinitialized
      if (capture_ctx.reinit_event.peek() || capture_ctx.reinit_request_event.peek()) {
        std::this_thread::sleep_for(20ms);
        continue;
      }
      // Wait for the display to be ready
      std::shared_ptr<platf::display_t> display;
      {
        auto lg = capture_ctx.display_wp.lock();
        if (capture_ctx.display_wp->expired()) {
          continue;
        }

        display = capture_ctx.display_wp->lock();
      }

      auto &encoder = encoder_for_session(config);

      // A rollback or newer paired target can arrive while an FFmpeg NVENC
      // session is being torn down. Build the replacement directly at the
      // latest exact target; successful session open remains the ack boundary.
      if (const auto request = adaptive_bitrate::get_live_bitrate_request()) {
        config.bitrate = request->target_bitrate_kbps;
      }

      auto encode_device = make_encode_device(*display, encoder, config, !config.input_only);
      if (!encode_device) {
        invalidate_live_probe_reuse();
        return;
      }

      // absolute mouse coordinates require that the dimensions of the screen are known
      touch_port_event->raise(make_port(display.get(), config));

      // Update client with our current HDR display state
      hdr_event->raise(make_hdr_info(*encode_device));

      bool session_initialized = false;
      encode_run(
        frame_nr,
        mail,
        images,
        config,
        display,
        std::move(encode_device),
        capture_ctx.reinit_event,
        capture_ctx.reinit_request_event,
        encoder,
        channel_data,
        packets,
        session_initialized,
        pacing_state ? &*pacing_state : nullptr
      );

      if (session_initialized) {
        // Ordinary display/bitrate rebuilds get a fresh initialization budget,
        // even if no packet was sent before the successful session ended.
        consecutive_init_failures = 0;
        continue;
      }
      if (shutdown_event->peek() || !images->running()) break;
      if (++consecutive_init_failures >= 5) {
        BOOST_LOG(error) << "Encoder initialization failed on five consecutive attempts; ending the stream. "sv
                         << "Check the encoder errors and available resources before reconnecting."sv;
        end_stream_encoder_cannot_serve(mail);
        break;
      }

      // Resource pressure may clear, but rebuilding once per captured frame
      // only repeats allocations until the client reports a no-video timeout.
      // Four retries wait 100/200/400/800 ms; cancellation remains responsive.
      const auto retry_at = std::chrono::steady_clock::now() +
                            100ms * (1u << (consecutive_init_failures - 1));
      while (!shutdown_event->peek() && images->running() &&
             std::chrono::steady_clock::now() < retry_at) {
        std::this_thread::sleep_for(20ms);
      }
    }
  }

  void capture_async(
    safe::mail_t mail,
    config_t &config,
    stream_packets::destination_t channel_data,
    packet_queue_t packets
  ) {
    auto shutdown_event = mail->event<bool>(mail::shutdown);

    auto images = std::make_shared<img_event_t::element_type>();
    auto lg = util::fail_guard([&]() {
      images->stop();
      shutdown_event->raise(true);
    });
    auto runtime_bitrate_lifetime_guard = util::fail_guard([] {
      adaptive_bitrate::set_runtime_update_supported(false, "capture_session_ended");
    });

    auto ref = capture_thread_async.ref();
    if (!ref) {
      return;
    }

    ref->capture_ctx_queue->raise(capture_ctx_t {
      images,
      config,
      channel_data,
      mail,
    });

    if (!ref->capture_ctx_queue->running()) {
      return;
    }

    int frame_nr = 1;

    // Encoding takes place on this thread
    platf::adjust_thread_priority(platf::thread_priority_e::high);

    encode_published_displays(frame_nr, mail, images, config, *ref.get(), channel_data, packets);
  }

  capture_preparation_e prepare_capture_for_launch(const config_t &config, std::shared_ptr<void> &preparation) {
#ifdef POLARIS_TESTS
    if (capture_prepare_test_hook) return (*capture_prepare_test_hook)(config, preparation);
#endif
#ifdef __linux__
    const auto &generation = config.capture_generation;
    if (config.input_only || generation.stream_mode != "desktop_display" ||
        generation.use_cage_compositor || generation.headless_mode ||
        !generation.exact_display_name.empty()) {
      return capture_preparation_e::ready;
    }
    // Match capture's encoder lease and backend dispatch. Do not run a probe or
    // select a different source to obtain screen-sharing permission.
    std::shared_lock encoder_state_lock {encoder_state_mutex};
    if (!chosen_encoder) {
      // Said here because the caller cannot tell this apart from a declined prompt, and because an
      // explicit encoder that failed its probe leaves no other trace at launch time.
      BOOST_LOG(warning) << "Capture preparation refused because no encoder is selected"sv;
      return capture_preparation_e::no_encoder;
    }
    return platf::prepare_desktop_capture(chosen_encoder->platform_formats->dev_type, config, preparation) ?
             capture_preparation_e::ready :
             capture_preparation_e::not_prepared;
#else
    return capture_preparation_e::ready;
#endif
  }

#ifdef POLARIS_TESTS
  void with_capture_preparation_for_tests(
      const std::function<capture_preparation_e(const config_t &, std::shared_ptr<void> &)> &prepare,
      const std::function<void()> &body) {
    const auto previous = capture_prepare_test_hook;
    capture_prepare_test_hook = &prepare;
    auto restore = util::fail_guard([previous] { capture_prepare_test_hook = previous; });
    body();
  }
#endif

  void capture(
    safe::mail_t mail,
    config_t config,
    stream_packets::destination_t channel_data
  ) {
    capture(mail, std::move(config), channel_data, mail::man->queue<packet_t>(mail::video_packets));
  }

  void capture(
    safe::mail_t mail,
    config_t config,
    stream_packets::destination_t channel_data,
    packet_queue_t packets
  ) {
    // A probe mutates chosen_encoder and the static encoder capability records.
    // Hold a shared lease for the full capture lifetime so a deferred cage
    // reprobe cannot invalidate state beneath an active video thread.
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    if (!chosen_encoder) {
      BOOST_LOG(error) << "Video capture refused because no encoder is selected; "sv
                       << "encoder probing must complete before a stream starts"sv;
      return;
    }

    auto idr_events = mail->event<bool>(mail::idr);

    idr_events->raise(true);
    config.capture_generation = proc::proc.capture_generation;
    if (config.capture_generation.empty()) {
      config.capture_generation = current_capture_generation_identity();
    }
#ifdef __linux__
    // Taken now, as the session starts, and never read again from the live configuration, which a
    // reload or a teardown can move while this session is still streaming.
    config.capture_request = capture_request_for_session(config.capture_generation);
#endif
    if (encoder_for_session(config).flags & PARALLEL_ENCODING) {
      capture_async(
        std::move(mail),
        config,
        channel_data,
        std::move(packets)
      );
    } else {
      safe::signal_t join_event;
      auto ref = capture_thread_sync.ref();
      ref->encode_session_ctx_queue.raise(sync_session_ctx_t {
        &join_event,
        mail->event<bool>(mail::shutdown),
        std::move(packets),
        std::move(idr_events),
        mail->event<hdr_info_t>(mail::hdr),
        mail->event<input::touch_port_t>(mail::touch_port),
        config,
        1,
        channel_data,
        mail,
      });

      // Wait for join signal
      join_event.view();
    }
  }

  enum validate_flag_e {
    VUI_PARAMS = 0x01,  ///< VUI parameters
  };

  int validate_avcodec_probe_packet(const AVPacket *packet, AVCodecID codec, std::string_view encoder_name) {
    const auto sps_status = cbs::inspect_sps(packet, codec);
    if (sps_status == cbs::sps_vui_status_e::unreadable &&
        codec == AV_CODEC_ID_H265 && encoder_name == "hevc_vulkan"sv) {
      BOOST_LOG(warning) << "Vulkan HEVC probe produced an unreadable packet; this codec is unavailable"sv;
      return -1;
    }
    return sps_status == cbs::sps_vui_status_e::present ? VUI_PARAMS : 0;
  }

  int validate_config(std::shared_ptr<platf::display_t> disp, const encoder_t &encoder, const config_t &config) {
    auto encode_device = make_encode_device(*disp, encoder, config);
    if (!encode_device) {
      invalidate_live_probe_reuse();
      return -1;
    }

    const bool needs_cpu_dummy_image =
      dynamic_cast<platf::avcodec_encode_device_t *>(encode_device.get()) &&
      !static_cast<platf::avcodec_encode_device_t *>(encode_device.get())->data;

    auto session = make_encode_session(disp, encoder, config, disp->width, disp->height, std::move(encode_device));
    if (!session) {
      return -1;
    }

    {
      // Image buffers are large, so we use a separate scope to free it immediately after convert()
      auto img = disp->alloc_img();
      if (needs_cpu_dummy_image && (!img || !img->data || img->row_pitch <= 0)) {
        img = make_cpu_dummy_img(disp->width, disp->height);
      }

      if (!img || disp->dummy_img(img.get())) {
        return -1;
      }

      auto frame = make_frame(img);
      if (session->convert(frame)) {
        invalidate_live_probe_reuse();
        return -1;
      }
    }

    session->request_idr_frame();

    auto packets = mail::man->queue<packet_t>(mail::video_packets);
    while (!packets->peek()) {
      if (encode(1, *session, packets, nullptr, {})) {
        return -1;
      }
    }

    auto packet = packets->pop();
    if (!packet->is_idr()) {
      BOOST_LOG(error) << "First packet type is not an IDR frame"sv;

      return -1;
    }

    int flag = 0;

    // This check only applies for H.264 and HEVC
    if (config.videoFormat <= 1) {
      if (auto packet_avcodec = dynamic_cast<packet_raw_avcodec *>(packet.get())) {
        const auto codec = config.videoFormat ? AV_CODEC_ID_H265 : AV_CODEC_ID_H264;
        flag = validate_avcodec_probe_packet(packet_avcodec->av_packet, codec, config.videoFormat ? encoder.hevc.name : encoder.h264.name);
        if (flag < 0) {
          return flag;
        }
      } else {
        // Don't check it for non-avcodec encoders.
        flag |= VUI_PARAMS;
      }
    }

#ifdef __linux__
    if (collecting_probe_drivers) {
      collecting_probe_drivers->include_capture_route(disp->encoder_probe_route());
      (void) collecting_probe_drivers->include_live_objects();
    }
#endif
    return flag;
  }

  bool validate_encoder(encoder_t &encoder, bool expect_failure) {
    const auto previous_probe_state = encoder_probe_in_progress;
    encoder_probe_in_progress = true;
    auto probe_state_guard = util::fail_guard([previous_probe_state]() {
      encoder_probe_in_progress = previous_probe_state;
    });
    // The probe asks for what the GPU may not have; FFmpeg's refusals are answers here, not faults.
    const logging::ffmpeg_errors_expected_t probe_refusals_expected;
#ifdef POLARIS_TESTS
    if (probe_test_hooks) return probe_test_hooks->validate(encoder, expect_failure);
#endif

    const auto output_name {display_device::map_output_name(config::video.output_name)};
    std::shared_ptr<platf::display_t> disp;

    BOOST_LOG(info) << "Trying encoder ["sv << encoder.name << ']';
    auto fg = util::fail_guard([&]() {
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] failed"sv;
    });

    auto test_hevc = active_hevc_mode >= 2 || (active_hevc_mode == 0 && !(encoder.flags & H264_ONLY));
    auto test_av1 = !(encoder.flags & NO_AV1) &&
                    (active_av1_mode >= 2 || (active_av1_mode == 0 && !(encoder.flags & H264_ONLY)));

    encoder.h264.capabilities.set();
    encoder.hevc.capabilities.set();
    encoder.av1.capabilities.set();

    // First, test encoder viability
    config_t config_max_ref_frames {1920, 1080, 60, 1000, 1, 1, 1, 0, 0, 0};
    config_t config_autoselect {1920, 1080, 60, 1000, 1, 0, 1, 0, 0, 0};

    // If the encoder isn't supported at all (not even H.264), bail early
    reset_display(disp, encoder.platform_formats->dev_type, output_name, config_autoselect);
    if (!disp) {
      return false;
    }
    if (!disp->is_codec_supported(encoder.h264.name, config_autoselect)) {
      fg.disable();
      BOOST_LOG(info) << "Encoder ["sv << encoder.name << "] is not supported on this GPU"sv;
      return false;
    }

    // If we're expecting failure, use the autoselect ref config first since that will always succeed
    // if the encoder is available.
    auto max_ref_frames_h264 = expect_failure ? -1 : validate_config(disp, encoder, config_max_ref_frames);
    auto autoselect_h264 = max_ref_frames_h264 >= 0 ? max_ref_frames_h264 : validate_config(disp, encoder, config_autoselect);
    if (autoselect_h264 < 0) {
      return false;
    } else if (expect_failure) {
      // We expected failure, but actually succeeded. Do the max_ref_frames probe we skipped.
      max_ref_frames_h264 = validate_config(disp, encoder, config_max_ref_frames);
    }

    std::vector<std::pair<validate_flag_e, encoder_t::flag_e>> packet_deficiencies {
      {VUI_PARAMS, encoder_t::VUI_PARAMETERS},
    };

    for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
      encoder.h264[encoder_flag] = (max_ref_frames_h264 & validate_flag && autoselect_h264 & validate_flag);
    }

    encoder.h264[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_h264 >= 0;
    encoder.h264[encoder_t::PASSED] = true;

    if (test_hevc) {
      config_max_ref_frames.videoFormat = 1;
      config_autoselect.videoFormat = 1;

      if (disp->is_codec_supported(encoder.hevc.name, config_autoselect)) {
        auto max_ref_frames_hevc = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // HEVC to also succeed with max ref frames specified if HEVC is supported.
        auto autoselect_hevc = (max_ref_frames_hevc >= 0 || max_ref_frames_h264 >= 0) ?
                                 max_ref_frames_hevc :
                                 validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.hevc[encoder_flag] = (max_ref_frames_hevc & validate_flag && autoselect_hevc & validate_flag);
        }

        encoder.hevc[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_hevc >= 0;
        encoder.hevc[encoder_t::PASSED] = max_ref_frames_hevc >= 0 || autoselect_hevc >= 0;
      } else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.hevc.name << "] is not supported on this GPU"sv;
        encoder.hevc.capabilities.reset();
      }
    } else {
      // Clear all cap bits for HEVC if we didn't probe it
      encoder.hevc.capabilities.reset();
    }

    if (test_av1) {
      config_max_ref_frames.videoFormat = 2;
      config_autoselect.videoFormat = 2;

      if (disp->is_codec_supported(encoder.av1.name, config_autoselect)) {
        auto max_ref_frames_av1 = validate_config(disp, encoder, config_max_ref_frames);

        // If H.264 succeeded with max ref frames specified, assume that we can count on
        // AV1 to also succeed with max ref frames specified if AV1 is supported.
        auto autoselect_av1 = (max_ref_frames_av1 >= 0 || max_ref_frames_h264 >= 0) ?
                                max_ref_frames_av1 :
                                validate_config(disp, encoder, config_autoselect);

        for (auto [validate_flag, encoder_flag] : packet_deficiencies) {
          encoder.av1[encoder_flag] = (max_ref_frames_av1 & validate_flag && autoselect_av1 & validate_flag);
        }

        encoder.av1[encoder_t::REF_FRAMES_RESTRICT] = max_ref_frames_av1 >= 0;
        encoder.av1[encoder_t::PASSED] = max_ref_frames_av1 >= 0 || autoselect_av1 >= 0;
      } else {
        BOOST_LOG(info) << "Encoder ["sv << encoder.av1.name << "] is not supported on this GPU"sv;
        encoder.av1.capabilities.reset();
      }
    } else {
      // Clear all cap bits for AV1 if we didn't probe it
      encoder.av1.capabilities.reset();
    }

    // Test HDR and YUV444 support.
    //
    // These are *capability* probes: each answers "does this optional feature
    // work?" and its only correct outcomes are supported / not-supported. A
    // probe must never be able to fail the whole encoder or an SDR session — but
    // the trial encode it runs can raise, not just return a negative status, on
    // some capture paths (observed: the nvenc 10-bit HEVC probe on the labwc
    // ext-image-copy DMA-BUF capture path deterministically threw a
    // std::length_error("basic_string::_M_replace_aux") from deep in the encoder
    // trial-encode/init — reached via make_nvenc_encode_device / init_encoder,
    // NOT the avcodec 8-bit-NV12 demotion, which the nvenc path never runs; the
    // exact string op has not yet been pinned, which is why the catch below now
    // logs the probe config to locate it on the next occurrence). That exception
    // used to propagate out of validate_encoder and trip its fail_guard,
    // rejecting nvenc entirely even though 8-bit SDR encoding works fine and the
    // stream is SDR. So every probe below treats a raised exception exactly like
    // a negative result: mark the capability unsupported and keep the encoder.
    {
      // H.264 is special because encoders may support YUV 4:4:4 without supporting 10-bit color depth
      if (encoder.flags & YUV444_SUPPORT) {
        config_t config_h264_yuv444 {1920, 1080, 60, 1000, 1, 0, 1, 0, 0, 1};
        try {
          encoder.h264[encoder_t::YUV444] = disp->is_codec_supported(encoder.h264.name, config_h264_yuv444) &&
                                            validate_config(disp, encoder, config_h264_yuv444) >= 0;
        } catch (const std::exception &e) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder.name << "] H.264 YUV444 capability probe raised ["sv
                             << e.what() << "] for videoFormat="sv << config_h264_yuv444.videoFormat
                             << " chromaSamplingType="sv << config_h264_yuv444.chromaSamplingType
                             << " dynamicRange="sv << config_h264_yuv444.dynamicRange
                             << "; marking YUV444 unsupported"sv;
          encoder.h264[encoder_t::YUV444] = false;
        } catch (...) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder.name
                             << "] H.264 YUV444 capability probe raised a non-standard exception for videoFormat="sv
                             << config_h264_yuv444.videoFormat << " chromaSamplingType="sv
                             << config_h264_yuv444.chromaSamplingType << " dynamicRange="sv
                             << config_h264_yuv444.dynamicRange << "; marking YUV444 unsupported"sv;
          encoder.h264[encoder_t::YUV444] = false;
        }
      } else {
        encoder.h264[encoder_t::YUV444] = false;
      }

      const config_t generic_hdr_config = {1920, 1080, 60, 1000, 1, 0, 3, 1, 1, 0};

      // Reset the display since we're switching from SDR to HDR
      reset_display(disp, encoder.platform_formats->dev_type, output_name, generic_hdr_config);
      if (!disp) {
        return false;
      }

      auto test_hdr_and_yuv444 = [&](auto &flag_map, auto video_format) {
        auto config = generic_hdr_config;
        config.videoFormat = video_format;

        if (!flag_map[encoder_t::PASSED]) {
          return;
        }

        // Any failure of this capability probe — negative status OR a raised
        // exception from the trial encode — means "HDR/YUV444 not available on
        // this encoder+capture combination", never "this encoder is broken".
        try {
          auto encoder_codec_name = encoder.codec_from_config(config).name;

          // Test 4:4:4 HDR first. If 4:4:4 is supported, 4:2:0 should also be supported.
          config.chromaSamplingType = 1;
          if ((encoder.flags & YUV444_SUPPORT) &&
              disp->is_codec_supported(encoder_codec_name, config) &&
              validate_config(disp, encoder, config) >= 0) {
            flag_map[encoder_t::DYNAMIC_RANGE] = true;
            flag_map[encoder_t::YUV444] = true;
            return;
          } else {
            flag_map[encoder_t::YUV444] = false;
          }

          // Test 4:2:0 HDR
          config.chromaSamplingType = 0;
          if (disp->is_codec_supported(encoder_codec_name, config) &&
              validate_config(disp, encoder, config) >= 0) {
            flag_map[encoder_t::DYNAMIC_RANGE] = true;
          } else {
            flag_map[encoder_t::DYNAMIC_RANGE] = false;
          }
        } catch (const std::exception &e) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder.name << "] HDR/YUV444 capability probe raised ["sv
                             << e.what() << "] for videoFormat="sv << config.videoFormat
                             << " chromaSamplingType="sv << config.chromaSamplingType
                             << " dynamicRange="sv << config.dynamicRange
                             << "; marking HDR/YUV444 unsupported and keeping the encoder for SDR"sv;
          flag_map[encoder_t::YUV444] = false;
          flag_map[encoder_t::DYNAMIC_RANGE] = false;
        } catch (...) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder.name
                             << "] HDR/YUV444 capability probe raised a non-standard exception for videoFormat="sv
                             << config.videoFormat << " chromaSamplingType="sv << config.chromaSamplingType
                             << " dynamicRange="sv << config.dynamicRange
                             << "; marking HDR/YUV444 unsupported and keeping the encoder for SDR"sv;
          flag_map[encoder_t::YUV444] = false;
          flag_map[encoder_t::DYNAMIC_RANGE] = false;
        }
      };

      // HDR is not supported with H.264. Don't bother even trying it.
      encoder.h264[encoder_t::DYNAMIC_RANGE] = false;

      test_hdr_and_yuv444(encoder.hevc, 1);
      test_hdr_and_yuv444(encoder.av1, 2);
    }

    encoder.h264[encoder_t::VUI_PARAMETERS] = encoder.h264[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];
    encoder.hevc[encoder_t::VUI_PARAMETERS] = encoder.hevc[encoder_t::VUI_PARAMETERS] && !config::sunshine.flags[config::flag::FORCE_VIDEO_HEADER_REPLACE];

    if (!encoder.h264[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": h264 missing sps->vui parameters"sv;
    }
    if (encoder.hevc[encoder_t::PASSED] && !encoder.hevc[encoder_t::VUI_PARAMETERS]) {
      BOOST_LOG(warning) << encoder.name << ": hevc missing sps->vui parameters"sv;
    }

    fg.disable();
    return true;
  }

  /**
   * @brief Get the path for the encoder probe cache file.
   */
  struct encoder_cache_entry_t {
    std::string encoder_name;
    codec_capability_state_t capability_state {};
    bool has_capability_data = false;
  };

  static std::filesystem::path get_encoder_cache_path() {
    return platf::appdata() / "encoder_cache.txt";
  }

  static std::optional<std::array<bool, 3>> parse_cached_yuv444_flags(std::string value) {
    std::array<bool, 3> flags {false, false, false};
    std::istringstream stream {std::move(value)};

    for (std::size_t index = 0; index < flags.size(); ++index) {
      std::string token;
      if (!std::getline(stream, token, ',')) {
        return std::nullopt;
      }

      token = trim_trailing_ascii_whitespace(std::move(token));
      if (token == "1") {
        flags[index] = true;
      } else if (token == "0") {
        flags[index] = false;
      } else {
        return std::nullopt;
      }
    }

    std::string extra_token;
    if (std::getline(stream, extra_token, ',')) {
      return std::nullopt;
    }

    return flags;
  }

  static std::string serialize_cached_yuv444_flags(const std::array<bool, 3> &flags) {
    std::ostringstream out;
    for (std::size_t index = 0; index < flags.size(); ++index) {
      if (index > 0) {
        out << ',';
      }
      out << (flags[index] ? '1' : '0');
    }
    return out.str();
  }

  /**
   * @brief Load the cached encoder name from a previous successful probe.
   * Returns the encoder name, or empty string if no valid cache exists.
   * Cache is invalidated if the GPU driver version changes.
   */
  static encoder_cache_entry_t load_encoder_cache(
    const std::filesystem::path &path,
    std::string_view current_driver,
    std::string_view current_topology
  ) {
    encoder_cache_entry_t entry;
    if (!std::filesystem::exists(path)) return entry;

    std::ifstream f(path);
    std::string cached_driver, cached_topology, cached_encoder;
    std::getline(f, cached_driver);
    std::getline(f, cached_topology);
    std::getline(f, cached_encoder);

    // Backward compatibility for the legacy two-line cache format.
    if (cached_encoder.empty()) {
      cached_encoder = cached_topology;
      cached_topology.clear();
    }

    cached_driver = trim_trailing_ascii_whitespace(std::move(cached_driver));
    cached_topology = trim_trailing_ascii_whitespace(std::move(cached_topology));
    cached_encoder = trim_trailing_ascii_whitespace(std::move(cached_encoder));
    if (cached_encoder.empty()) return entry;

    if (!current_driver.empty() && cached_driver != current_driver) {
      BOOST_LOG(info) << "Encoder cache invalidated: driver changed from " << cached_driver << " to " << current_driver;
      std::filesystem::remove(path);
      return entry;
    }

    if (!cached_topology.empty()) {
      if (cached_topology != current_topology) {
        BOOST_LOG(info) << "Encoder cache invalidated: topology changed from ["sv
                        << cached_topology << "] to ["sv << current_topology << ']';
        std::filesystem::remove(path);
        return entry;
      }
    }

    entry.encoder_name = cached_encoder;

    std::string cached_hevc_mode, cached_av1_mode, cached_yuv444;
    std::getline(f, cached_hevc_mode);
    std::getline(f, cached_av1_mode);
    std::getline(f, cached_yuv444);

    cached_hevc_mode = trim_trailing_ascii_whitespace(std::move(cached_hevc_mode));
    cached_av1_mode = trim_trailing_ascii_whitespace(std::move(cached_av1_mode));
    cached_yuv444 = trim_trailing_ascii_whitespace(std::move(cached_yuv444));

    if (!cached_hevc_mode.empty() && !cached_av1_mode.empty() && !cached_yuv444.empty()) {
      try {
        entry.capability_state.hevc_mode = std::stoi(cached_hevc_mode);
        entry.capability_state.av1_mode = std::stoi(cached_av1_mode);
        auto cached_flags = parse_cached_yuv444_flags(cached_yuv444);
        if (cached_flags) {
          entry.capability_state.yuv444_for_codec = *cached_flags;
          entry.has_capability_data = true;
        }
      } catch (const std::exception &) {
        entry.has_capability_data = false;
      }
    }

    return entry;
  }

  static encoder_cache_entry_t load_encoder_cache() {
    const auto current_driver = current_nvidia_driver_version();
    const auto current_topology = current_encoder_topology_key();
    return load_encoder_cache(get_encoder_cache_path(), current_driver, current_topology);
  }

  /**
   * @brief Save the successfully probed encoder name to cache.
   */
  static bool save_encoder_cache(
    const std::filesystem::path &path,
    std::string_view driver,
    std::string_view topology,
    std::string_view encoder_name,
    const codec_capability_state_t &capability_state
  ) {
    std::error_code ec;
    if (!path.parent_path().empty()) {
      std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream f(path);
    if (!f.is_open()) {
      return false;
    }

    f << driver << "\n"
      << topology << "\n"
      << encoder_name << "\n"
      << capability_state.hevc_mode << "\n"
      << capability_state.av1_mode << "\n"
      << serialize_cached_yuv444_flags(capability_state.yuv444_for_codec) << "\n";
    return true;
  }

  static void save_encoder_cache(const std::string &encoder_name, const codec_capability_state_t &capability_state) {
    auto path = get_encoder_cache_path();
    auto driver = current_nvidia_driver_version();
    auto topology = current_encoder_topology_key();

    (void) save_encoder_cache(path, driver, topology, encoder_name, capability_state);
    BOOST_LOG(info) << "Encoder cache saved: " << encoder_name << " (driver " << driver
                    << ", topology " << topology << ")";
  }

  static int probe_encoders_impl(
    bool strict_configured_encoder,
    bool save_successful_cache,
    bool keep_previous_selection_on_failure
  );

  int probe_encoders(bool strict_configured_encoder, bool save_successful_cache) {
    return probe_encoders_impl(strict_configured_encoder, save_successful_cache, false);
  }

  /**
   * @param keep_previous_selection_on_failure Put the encoder selected before this probe back when no
   *        encoder passes, as a strict probe does. A refresh between launches asks for it: the host goes
   *        on advertising what that encoder serves, where it would advertise H.264 alone with no
   *        encoder, and the next launch probes again, since this probe retired probe reuse.
   */
  static int probe_encoders_impl(
    bool strict_configured_encoder,
    bool save_successful_cache,
    bool keep_previous_selection_on_failure
  ) {
    if (!allow_encoder_probing()) {
      // Error already logged
      return -1;
    }

    // Probing resets and rewrites the selected encoder and its capability
    // fields. Keep that mutation exclusive with every capture that consumes
    // the same process-wide state.
    std::unique_lock encoder_state_lock {encoder_state_mutex, std::defer_lock};
    if (!encoder_state_lock.try_lock_for(2s)) {
      BOOST_LOG(error) << "Encoder probe refused because active video capture did not quiesce within 2 seconds"sv;
      return -1;
    }

    auto encoder_list = encoders;
    auto selection_plan = planned_encoder_selection_info();

    // Vulkan Video is an explicit experimental choice. Falling back after its
    // runtime-specific capture probe fails makes the UI claim Vulkan while the
    // session silently runs another encoder, so Vulkan always uses strict
    // configured-encoder semantics even at legacy non-strict call sites.
    const bool require_configured_encoder =
      strict_configured_encoder || config::video.encoder == "vulkan"sv;

#ifdef POLARIS_BUILD_VULKAN
    // Auto promotes Vulkan on AMD for two routes. labwc has a live first-frame
    // validation and can retire a failed DMA-BUF route to the RAM uploader.
    // Gamescope Stream gives Vulkan its frames through the RAM uploader, the
    // device this probe runs, so a failed probe falls back to VA-API below;
    // strict semantics stay with an explicit encoder = vulkan. Other routes
    // remain explicit until they carry a live-frame contract, and a stale cache
    // entry cannot opt them in.
    const bool automatic_vulkan_candidate =
      config::video.encoder.empty() &&
      linux_encoder_auto_policy::admits_vulkan(selection_plan.policy);
    if (config::video.encoder != "vulkan"sv && !automatic_vulkan_candidate) {
      std::erase(encoder_list, &vulkan);
    }
#endif

    const auto identity_before = current_probe_identity(chosen_encoder ? chosen_encoder->name : std::string_view(config::video.encoder));
    if (chosen_encoder && successful_probe.reusable(
          identity_before, chosen_encoder->name, config::video.encoder,
          probe_reuse::live_probe_mandatory(
            (chosen_encoder->flags & ALWAYS_REPROBE) != 0,
            selection_plan.exact_live_probe_required,
            config::video.encoder,
            chosen_encoder->name
          ))) {
      BOOST_LOG(info) << "Encoder probe reused: unchanged live GPU, driver, capture generation and settings"sv;
      return 0;
    }
    // Every failed/partial probe retires the previous reuse authority, even if
    // strict selection restores previous advertised state for compatibility.
    const auto successful_epoch = successful_probe.begin_probe();
#ifdef __linux__
    if (!identity_before) probe_drivers.reset();
    const auto previous_collection = collecting_probe_drivers;
    collecting_probe_drivers = probe_drivers ? probe_drivers :
      std::make_shared<platf::encoder_probe_identity::driver_proof_t>();
    auto restore_collection = util::fail_guard([previous_collection] { collecting_probe_drivers = previous_collection; });
#endif

    // Try to use cached encoder from previous successful probe (skip straight to it)
    auto cached_entry = load_encoder_cache();
    if (!cached_entry.encoder_name.empty()) {
      // Reorder encoder_list to try the cached encoder first
      for (auto it = encoder_list.begin(); it != encoder_list.end(); ++it) {
        if (std::string((*it)->name) == cached_entry.encoder_name && it != encoder_list.begin()) {
          auto encoder = *it;
          encoder_list.erase(it);
          encoder_list.insert(encoder_list.begin(), encoder);
          BOOST_LOG(info) << "Encoder cache hit: trying " << cached_entry.encoder_name << " first";
          break;
        }
      }
    }

    // Hardware policy wins over cache order. The cache proves that an encoder
    // worked for this topology; it does not override a newer vendor/route
    // preference. Explicit encoder selection is handled separately below.
    if (config::video.encoder.empty()) {
      auto prioritize_encoder = [&](std::string_view name, std::size_t target_index) {
        const auto found = std::find_if(encoder_list.begin(), encoder_list.end(), [&](const auto *encoder) {
          return encoder->name == name;
        });
        if (found == encoder_list.end()) {
          return;
        }
        auto *encoder = *found;
        encoder_list.erase(found);
        const auto insertion_index = std::min(target_index, encoder_list.size());
        encoder_list.insert(encoder_list.begin() + static_cast<std::ptrdiff_t>(insertion_index), encoder);
      };

      prioritize_encoder(selection_plan.preferred_encoder, 0);
      // Both Vulkan policies name VA-API as their fallback; try it straight after.
      if (selection_plan.fallback_encoder == "vaapi") {
        prioritize_encoder("vaapi", 1);
      }
    }

    // Restart encoder selection
    auto previous_encoder = chosen_encoder;
    const auto previous_encoder_selection_info = encoder_selection_info;
    const auto previous_hevc_mode = active_hevc_mode;
    const auto previous_av1_mode = active_av1_mode;
    const auto previous_ref_frames_invalidation = last_encoder_probe_supported_ref_frames_invalidation;
    const auto previous_yuv444_for_codec = last_encoder_probe_supported_yuv444_for_codec;
    const auto previous_vulkan_quality_levels = load_vulkan_quality_levels();
    auto restore_previous_probe_state = [&]() {
      chosen_encoder = previous_encoder;
      active_hevc_mode = previous_hevc_mode;
      active_av1_mode = previous_av1_mode;
      last_encoder_probe_supported_ref_frames_invalidation = previous_ref_frames_invalidation;
      last_encoder_probe_supported_yuv444_for_codec = previous_yuv444_for_codec;
      store_vulkan_quality_levels(previous_vulkan_quality_levels);
      encoder_selection_info = previous_encoder_selection_info;
    };
    reset_encoder_probe_state_unlocked(false);
    encoder_selection_info = selection_plan;

    // The portal capture does not connect to its PipeWire source while probing;
    // it encodes a dummy image instead ("portal: Probe mode — using dummy").
    // With no stream there is no DMA-BUF, so make_avcodec_encode_device falls
    // back to the SHM->CUDA converter, which only accepts NV12. Main10 then
    // fails on the capture device, before the encoder is ever asked, and the
    // failure says nothing about the live path: that one negotiates a 10-bit
    // DMA-BUF (xBGR_210LE from gamescope in HDR mode) and feeds P010 through
    // cuda_dmabuf_t. Zeroing the mode here drops the Main10 bits from
    // ServerCodecModeSupport, so clients refuse to start an HDR stream at all
    // and the host never gets the chance to prove itself.
    const bool main10_probe_is_authoritative = video::main10_probe_is_authoritative(
      config::video.capture,
      config::video.linux_display.stream_mode
    );

    auto adjust_encoder_constraints = [&](encoder_t *encoder) {
      // If we can't satisfy both the encoder and codec requirement, prefer the encoder over codec support
      if (active_hevc_mode == 3 &&
          (!encoder->hevc[encoder_t::PASSED] || !encoder->hevc[encoder_t::DYNAMIC_RANGE])) {
        // The dummy source is NV12, so an 8-bit failure is authoritative: an
        // encoder that could not pass at all has nothing to say about 10-bit.
        // Overriding there would advertise Main10 on a host with no HEVC and
        // fail at stream start, where it falls back to H.264 cleanly today.
        if (main10_probe_is_authoritative || !encoder->hevc[encoder_t::PASSED]) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC Main10 on this system"sv;
          active_hevc_mode = 0;
        } else {
          BOOST_LOG(info) << "Encoder ["sv << encoder->name
                          << "] failed the HEVC Main10 probe against the portal's dummy source; keeping the configured mode because that probe cannot reach the live 10-bit DMA-BUF path"sv;
          // make_encode_session() gates the live stream on this same flag, so
          // clearing the mode alone would still refuse HDR at launch with
          // "dynamic range not supported". The probe could not judge it either
          // way; let the live path try and fail loudly if the capture really
          // cannot deliver 10 bits.
          encoder->hevc[encoder_t::DYNAMIC_RANGE] = 1;
        }
      } else if (active_hevc_mode == 2 && !encoder->hevc[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support HEVC on this system"sv;
        active_hevc_mode = 0;
      }

      if (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE]) {
        if (main10_probe_is_authoritative || !encoder->av1[encoder_t::PASSED]) {
          BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 Main10 on this system"sv;
          active_av1_mode = 0;
        } else {
          BOOST_LOG(info) << "Encoder ["sv << encoder->name
                          << "] failed the AV1 Main10 probe against the portal's dummy source; keeping the configured mode because that probe cannot reach the live 10-bit DMA-BUF path"sv;
          encoder->av1[encoder_t::DYNAMIC_RANGE] = 1;
        }
      } else if (active_av1_mode == 2 && !encoder->av1[encoder_t::PASSED]) {
        BOOST_LOG(warning) << "Encoder ["sv << encoder->name << "] does not support AV1 on this system"sv;
        active_av1_mode = 0;
      }
    };

    if (!config::video.encoder.empty()) {
      // If there is a specific encoder specified, use it if it passes validation
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        if (encoder->name == config::video.encoder) {
          // Remove the encoder from the list entirely if it fails validation
          if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
            pos = encoder_list.erase(pos);
            break;
          }

          // We will return an encoder here even if it fails one of the codec requirements specified by the user
          adjust_encoder_constraints(encoder);

          chosen_encoder = encoder;
          break;
        }

        pos++;
      });

      if (chosen_encoder == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder matching ["sv << config::video.encoder << ']';
      }
    }

    if (require_configured_encoder && !config::video.encoder.empty() && chosen_encoder == nullptr) {
      BOOST_LOG(info) << "Configured encoder ["sv << config::video.encoder
                      << "] failed strict runtime probe; not trying fallback encoders"sv;
      restore_previous_probe_state();
      return -1;
    }

    BOOST_LOG(info) << "// Testing for available encoders, this may generate errors. You can safely ignore those errors. //"sv;

    // If we haven't found an encoder yet, but we want one with specific codec support, search for that now.
    if (chosen_encoder == nullptr && (active_hevc_mode >= 2 || active_av1_mode >= 2)) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // Remove the encoder from the list entirely if it fails validation
        if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // Skip it if it doesn't support the specified codec at all
        if ((active_hevc_mode >= 2 && !encoder->hevc[encoder_t::PASSED]) ||
            (active_av1_mode >= 2 && !encoder->av1[encoder_t::PASSED])) {
          pos++;
          continue;
        }

        // Skip it if it doesn't support HDR on the specified codec
        if ((active_hevc_mode == 3 && !encoder->hevc[encoder_t::DYNAMIC_RANGE]) ||
            (active_av1_mode == 3 && !encoder->av1[encoder_t::DYNAMIC_RANGE])) {
          pos++;
          continue;
        }

        chosen_encoder = encoder;
        break;
      });

      if (chosen_encoder == nullptr) {
        BOOST_LOG(error) << "Couldn't find any working encoder that meets HEVC/AV1 requirements"sv;
      }
    }

    // If no encoder was specified or the specified encoder was unusable, keep trying
    // the remaining encoders until we find one that passes validation.
    if (chosen_encoder == nullptr) {
      KITTY_WHILE_LOOP(auto pos = std::begin(encoder_list), pos != std::end(encoder_list), {
        auto encoder = *pos;

        // If we've used a previous encoder and it's not this one, we expect this encoder to
        // fail to validate. It will use a slightly different order of checks to more quickly
        // eliminate failing encoders.
        if (!validate_encoder(*encoder, previous_encoder && previous_encoder != encoder)) {
          pos = encoder_list.erase(pos);
          continue;
        }

        // We will return an encoder here even if it fails one of the codec requirements specified by the user
        adjust_encoder_constraints(encoder);

        chosen_encoder = encoder;
        break;
      });
    }

    if (chosen_encoder == nullptr && keep_previous_selection_on_failure) {
      BOOST_LOG(warning) << "No encoder passed the probe; keeping the encoder selected before it"sv;
      restore_previous_probe_state();
      return -1;
    }

    if (chosen_encoder == nullptr) {
      encoder_selection_info.reason += " No compatible encoder passed runtime validation.";
      const auto output_name {display_device::map_output_name(config::video.output_name)};
      BOOST_LOG(fatal) << "Unable to find display or encoder during startup."sv;
      if (!config::video.adapter_name.empty() || !output_name.empty()) {
        BOOST_LOG(fatal) << "Please ensure your manually chosen GPU and monitor are connected and powered on."sv;
      } else {
        BOOST_LOG(fatal) << "Please check that a display is connected and powered on."sv;
      }
      return -1;
    }

    BOOST_LOG(info);
    BOOST_LOG(info) << "// Ignore any errors mentioned above, they are not relevant. //"sv;
    BOOST_LOG(info);

    auto &encoder = *chosen_encoder;
#ifdef POLARIS_BUILD_VULKAN
    if (&encoder == &vulkan && selection_plan.vulkan_withholds_hdr) {
      // See vulkan_offers_no_hdr() and explicit_vulkan_offers_no_hdr(). Cleared before the
      // advertised modes are worked out below, so the host offers HEVC Main without Main10 and the
      // encoder cache records the same. Under Auto the codec settings that ask for HDR never reach
      // here, because they keep VA-API; for an explicit encoder = vulkan, HEVC Support set to
      // advertise HDR does not reach here either, and is kept as written.
      encoder.h264[encoder_t::DYNAMIC_RANGE] = false;
      encoder.hevc[encoder_t::DYNAMIC_RANGE] = false;
      encoder.av1[encoder_t::DYNAMIC_RANGE] = false;
      if (selection_plan.mode == "explicit") {
        BOOST_LOG(info) << "Vulkan Video: encoder = vulkan on Gamescope Stream reads each frame through "sv
                        << "system memory as 8-bit BGRA, so this host offers no HDR with it; HEVC "sv
                        << "Support set to advertise HDR (hevc_mode = 3) offers it anyway, and such a "sv
                        << "stream ends at its first 10-bit frame"sv;
      } else {
        BOOST_LOG(info) << "encoder_auto: Vulkan Video on Gamescope Stream reads each frame through "sv
                        << "system memory as 8-bit BGRA, so this host offers no HDR with it; setting "sv
                        << "HEVC or AV1 Support to advertise HDR keeps VA-API"sv;
      }
    }
#endif
    if (encoder_selection_info.gpu_driver == "nvidia") {
      encoder_selection_info.driver_version = current_nvidia_driver_version();
    }
    finalize_encoder_selection_info(encoder_selection_info, encoder.name);

    // A configured encoder that fails validation is quietly replaced by the
    // fallback search above, and the stream still comes up. The user set an
    // encoder, got a different one, and only a log line ever said so.
    if (!config::video.encoder.empty()) {
      verified_action::confirm(
        "video.configured_encoder",
        "Encode with the encoder this host is configured to use",
        config::video.encoder,
        encoder.name
      );
    }

    last_encoder_probe_supported_ref_frames_invalidation = (encoder.flags & REF_FRAMES_INVALIDATION);
    last_encoder_probe_supported_yuv444_for_codec[0] = encoder.h264[encoder_t::PASSED] &&
                                                       encoder.h264[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[1] = encoder.hevc[encoder_t::PASSED] &&
                                                       encoder.hevc[encoder_t::YUV444];
    last_encoder_probe_supported_yuv444_for_codec[2] = encoder.av1[encoder_t::PASSED] &&
                                                       encoder.av1[encoder_t::YUV444];

    BOOST_LOG(debug) << "------  h264 ------"sv;
    for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
      auto flag = (encoder_t::flag_e) x;
      BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.h264[flag] ? ": supported"sv : ": unsupported"sv);
    }
    BOOST_LOG(debug) << "-------------------"sv;
    BOOST_LOG(info) << "Found H.264 encoder: "sv << encoder.h264.name << " ["sv << encoder.name << ']';

    if (encoder.hevc[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  hevc ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.hevc[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found HEVC encoder: "sv << encoder.hevc.name << " ["sv << encoder.name << ']';
    }

    if (encoder.av1[encoder_t::PASSED]) {
      BOOST_LOG(debug) << "------  av1 ------"sv;
      for (int x = 0; x < encoder_t::MAX_FLAGS; ++x) {
        auto flag = (encoder_t::flag_e) x;
        BOOST_LOG(debug) << encoder_t::from_flag(flag) << (encoder.av1[flag] ? ": supported"sv : ": unsupported"sv);
      }
      BOOST_LOG(debug) << "-------------------"sv;

      BOOST_LOG(info) << "Found AV1 encoder: "sv << encoder.av1.name << " ["sv << encoder.name << ']';
    }

    if (active_hevc_mode == 0) {
      active_hevc_mode = encoder.hevc[encoder_t::PASSED] ? (encoder.hevc[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    if (active_av1_mode == 0) {
      active_av1_mode = encoder.av1[encoder_t::PASSED] ? (encoder.av1[encoder_t::DYNAMIC_RANGE] ? 3 : 2) : 1;
    }

    if (save_successful_cache) {
      // Cache the successful encoder and its effective codec capabilities for accurate prelaunch advertising.
      save_encoder_cache(
        std::string(encoder.name),
        codec_capability_state_t {
          active_hevc_mode,
          active_av1_mode,
          last_encoder_probe_supported_yuv444_for_codec
        }
      );
    } else {
      BOOST_LOG(info) << "Encoder cache not updated for temporary runtime probe"sv;
    }

#ifdef __linux__
    probe_drivers = collecting_probe_drivers;
#endif
    const auto identity_after = current_probe_identity(encoder.name);
    successful_probe.remember(identity_before, identity_after, encoder.name, successful_epoch);

    // exact_live_probe_required is only the Auto policy's input to probe reuse, and only Auto sets
    // it. #635 read the flag as a check the probe had failed, so the line keeps the field's name,
    // which Doctor and Nova use, and says what it is whatever its value. next_probe_reuse is the
    // reuse gate's own answer: reusable() asked with the identity just recorded and the inputs the
    // gate at the top of the next probe uses. It says reuse only where that gate would give it,
    // which is NVENC on the labwc private compositor, and otherwise says why a fresh probe runs.
    // It is logged here, after remember(), because nothing before it knows what was recorded.
    const bool always_reprobe = (encoder.flags & ALWAYS_REPROBE) != 0;
    const bool gate_reuses = successful_probe.reusable(
      identity_after,
      encoder.name,
      config::video.encoder,
      probe_reuse::live_probe_mandatory(
        always_reprobe,
        selection_plan.exact_live_probe_required,
        config::video.encoder,
        encoder.name
      )
    );
    BOOST_LOG(info) << "encoder_auto: mode="sv << encoder_selection_info.mode
                    << " driver="sv << (encoder_selection_info.gpu_driver.empty() ? "unknown" : encoder_selection_info.gpu_driver)
                    << " policy="sv << encoder_selection_info.policy
                    << " preferred="sv << encoder_selection_info.preferred_encoder
                    << " selected="sv << encoder_selection_info.selected_encoder
                    << " fallback_used="sv << encoder_selection_info.fallback_used
                    << " exact_live_probe_required="sv << encoder_selection_info.exact_live_probe_required
                    << " (Auto policy flag, not a probe result)"sv
                    << " next_probe_reuse="sv
                    << probe_reuse::next_probe_reuse(
                         gate_reuses,
                         always_reprobe,
                         selection_plan.exact_live_probe_required,
                         config::video.encoder,
                         encoder.name,
                         probe_route_carries_identity(encoder.name)
                       );
    return 0;
  }

  // Linux only declaration
  typedef int (*vaapi_init_avcodec_hardware_input_buffer_fn)(platf::avcodec_encode_device_t *encode_device, AVBufferRef **hw_device_buf);

  util::Either<avcodec_buffer_t, int> vaapi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    // If an egl hwdevice
    if (encode_device->data) {
      if (((vaapi_init_avcodec_hardware_input_buffer_fn) encode_device->data)(encode_device, &hw_device_buf)) {
        return -1;
      }

      return hw_device_buf;
    }

    auto render_device = config::video.adapter_name.empty() ? nullptr : config::video.adapter_name.c_str();

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VAAPI, render_device, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VAAPI device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

#ifdef POLARIS_BUILD_VULKAN
  using vulkan_init_avcodec_hardware_input_buffer_fn = int (*)(platf::avcodec_encode_device_t *encode_device, AVBufferRef **hw_device_buf);

  util::Either<avcodec_buffer_t, int> vulkan_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    if (encode_device && encode_device->data) {
      if (((vulkan_init_avcodec_hardware_input_buffer_fn) encode_device->data)(encode_device, &hw_device_buf)) {
        return -1;
      }
    } else {
      const auto render_device = config::video.adapter_name.empty() ? platf::default_render_device() : config::video.adapter_name;
      auto status = av_hwdevice_ctx_create(
        &hw_device_buf,
        AV_HWDEVICE_TYPE_VULKAN,
        render_device.empty() ? nullptr : render_device.c_str(),
        nullptr,
        0
      );
      if (status < 0) {
        char string[AV_ERROR_MAX_STRING_SIZE];
        BOOST_LOG(error) << "Failed to create a Vulkan device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
        return -1;
      }

      BOOST_LOG(info) << "Using Vulkan Video device "sv << (render_device.empty() ? "(auto)" : render_device);
    }

    // Record the driver's reported quality levels for each codec so the configured level can be clamped to a value the driver actually supports and the web UI offers only real levels. A failure here must not abort session creation: unknown counts simply pass through (FFmpeg validates them at open).
    std::array<int, 3> quality_levels;
    if (vk::query_vulkan_quality_levels(hw_device_buf.get(), quality_levels) == 0) {
      store_vulkan_quality_levels(quality_levels);
      const auto level_or_unknown = [](int levels) -> std::string { return levels >= 0 ? std::to_string(levels) : "unknown"; };
      BOOST_LOG(info)
        << "Vulkan Video driver reports maxQualityLevels: H.264 ["sv
        << level_or_unknown(quality_levels[0])
        << "], HEVC ["sv
        << level_or_unknown(quality_levels[1])
        << "], AV1 ["sv
        << level_or_unknown(quality_levels[2])
        << ']';
    }

    return hw_device_buf;
  }
#endif

  util::Either<avcodec_buffer_t, int> cuda_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    std::string cuda_device;
    if (encode_device && encode_device->hardware_device_index &&
        *encode_device->hardware_device_index >= 0) {
      cuda_device = std::to_string(*encode_device->hardware_device_index);
    }

    auto status = av_hwdevice_ctx_create(
      &hw_device_buf,
      AV_HWDEVICE_TYPE_CUDA,
      cuda_device.empty() ? nullptr : cuda_device.c_str(),
      nullptr,
      1 /* AV_CUDA_USE_PRIMARY_CONTEXT */);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a CUDA device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

  util::Either<avcodec_buffer_t, int> vt_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t hw_device_buf;

    auto status = av_hwdevice_ctx_create(&hw_device_buf, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0);
    if (status < 0) {
      char string[AV_ERROR_MAX_STRING_SIZE];
      BOOST_LOG(error) << "Failed to create a VideoToolbox device: "sv << av_make_error_string(string, AV_ERROR_MAX_STRING_SIZE, status);
      return -1;
    }

    return hw_device_buf;
  }

#ifdef _WIN32
}

void do_nothing(void *) {
}

namespace video {
  util::Either<avcodec_buffer_t, int> dxgi_init_avcodec_hardware_input_buffer(platf::avcodec_encode_device_t *encode_device) {
    avcodec_buffer_t ctx_buf {av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA)};
    auto ctx = (AVD3D11VADeviceContext *) ((AVHWDeviceContext *) ctx_buf->data)->hwctx;

    std::fill_n((std::uint8_t *) ctx, sizeof(AVD3D11VADeviceContext), 0);

    auto device = (ID3D11Device *) encode_device->data;

    device->AddRef();
    ctx->device = device;

    ctx->lock_ctx = (void *) 1;
    ctx->lock = do_nothing;
    ctx->unlock = do_nothing;

    auto err = av_hwdevice_ctx_init(ctx_buf.get());
    if (err) {
      char err_str[AV_ERROR_MAX_STRING_SIZE] {0};
      BOOST_LOG(error) << "Failed to create FFMpeg hardware device context: "sv << av_make_error_string(err_str, AV_ERROR_MAX_STRING_SIZE, err);

      return err;
    }

    return ctx_buf;
  }
#endif

  int start_capture_async(capture_thread_async_ctx_t &capture_thread_ctx) {
    capture_thread_ctx.encoder_p = chosen_encoder;
    capture_thread_ctx.reinit_event.reset();
    capture_thread_ctx.reinit_request_event.reset();

    capture_thread_ctx.capture_ctx_queue = std::make_shared<safe::queue_t<capture_ctx_t>>(30);

    capture_thread_ctx.capture_thread = std::thread {
      captureThread,
      capture_thread_ctx.capture_ctx_queue,
      std::ref(capture_thread_ctx.display_wp),
      std::ref(capture_thread_ctx.reinit_event),
      std::ref(capture_thread_ctx.reinit_request_event),
      std::ref(*capture_thread_ctx.encoder_p)
    };

    return 0;
  }

  void end_capture_async(capture_thread_async_ctx_t &capture_thread_ctx) {
    capture_thread_ctx.capture_ctx_queue->stop();

    capture_thread_ctx.capture_thread.join();
  }

  int start_capture_sync(capture_thread_sync_ctx_t &ctx) {
    std::thread {&captureThreadSync}.detach();
    return 0;
  }

  void end_capture_sync(capture_thread_sync_ctx_t &ctx) {
  }

  codec_capability_state_t advertised_codec_capability_state() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    codec_capability_state_t capability_state {
      active_hevc_mode,
      active_av1_mode,
      last_encoder_probe_supported_yuv444_for_codec
    };

#ifdef __linux__
    if (config::video.linux_display.use_cage_compositor && !chosen_encoder) {
      auto cached_entry = load_encoder_cache();
      if (cached_entry.has_capability_data) {
        return cached_entry.capability_state;
      }
    }
#endif

    return capability_state;
  }

  bool advertised_codec_capability_state_ready() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    if (chosen_encoder) {
      return true;
    }

#ifdef __linux__
    if (config::video.linux_display.use_cage_compositor) {
      return load_encoder_cache().has_capability_data;
    }
#endif

    return false;
  }

  int advertised_vulkan_quality_max() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

#ifdef POLARIS_BUILD_VULKAN
    if (!chosen_encoder || chosen_encoder->name != "vulkan"sv) {
      return -1;
    }
#endif

    const bool include_av1 = chosen_encoder && !(chosen_encoder->flags & NO_AV1);
    return vulkan_quality_max(load_vulkan_quality_levels(), include_av1);
  }

  namespace {
    /// Guards auto_plan_refresh_failed_change alone. Nothing else is taken while it is held, so it
    /// can be taken under the encoder state lock and under the refresh lock alike.
    std::mutex auto_plan_refresh_failed_change_mutex;
    /// The plan change a refresh last probed and failed, "<probed under> -> <planned>", so a client
    /// that polls serverinfo does not run a failing probe on every poll. It belongs to the encoder
    /// that probe failed to replace: every probe and every reset replaces that encoder and clears
    /// it, and so does a request that finds the plan back where that encoder was probed.
    std::string auto_plan_refresh_failed_change;

    void forget_failed_auto_plan_refresh() {
      std::scoped_lock lock {auto_plan_refresh_failed_change_mutex};
      auto_plan_refresh_failed_change.clear();
    }

    void remember_failed_auto_plan_refresh(const std::string &change) {
      std::scoped_lock lock {auto_plan_refresh_failed_change_mutex};
      auto_plan_refresh_failed_change = change;
    }

    bool auto_plan_refresh_failed_before(const std::string &change) {
      std::scoped_lock lock {auto_plan_refresh_failed_change_mutex};
      return change == auto_plan_refresh_failed_change;
    }
  }  // namespace

  static void reset_encoder_probe_state_unlocked(bool invalidate_reuse) {
    forget_failed_auto_plan_refresh();
    if (invalidate_reuse) {
      successful_probe.invalidate();
#ifdef __linux__
      probe_drivers.reset();
#endif
    }
    chosen_encoder = nullptr;
    encoder_selection_info = {};
    active_hevc_mode = config::video.hevc_mode;
    active_av1_mode = config::video.av1_mode;
    last_encoder_probe_supported_ref_frames_invalidation = false;
    last_encoder_probe_supported_yuv444_for_codec = {false, false, false};
    store_vulkan_quality_levels({-1, -1, -1});
  }

  void invalidate_encoder_probe_reuse() {
    successful_probe.invalidate();
  }

  void reset_encoder_probe_state() {
    successful_probe.invalidate();
    std::unique_lock encoder_state_lock {encoder_state_mutex, std::defer_lock};
    if (!encoder_state_lock.try_lock_for(2s)) {
      BOOST_LOG(warning) << "Encoder state reset deferred because active video capture did not quiesce within 2 seconds"sv;
      return;
    }
    reset_encoder_probe_state_unlocked();
  }

  namespace {
    /// Held across a refresh's probe: the requests that call it run concurrently, and one probe is
    /// enough for all of them.
    std::mutex auto_plan_refresh_mutex;

    /// What the advertised codecs depend on in a plan: its policy, and whether Vulkan Video offers HDR
    /// under it. Auto's policy decides both. An explicit encoder = vulkan keeps the policy "explicit"
    /// on every route and withholds HDR on Gamescope Stream alone, so its route shows only in the
    /// second, and a host that moves into or out of Gamescope Stream probes again.
    std::string advertised_plan_key(const encoder_selection_info_t &info) {
      return info.vulkan_withholds_hdr ? info.policy + " without Vulkan Video HDR" : info.policy;
    }

    auto_plan_refresh_e refresh_advertised_codecs_for_auto_plan_impl(bool stream_active, bool save_cache) {
#ifdef __linux__
      // "<plan the advertised codecs were probed under> -> <plan the host has now>", or nothing
      // when the two agree or no probe chose an encoder.
      const auto plan_change = []() -> std::optional<std::string> {
        std::string probed_under;
        {
          std::shared_lock encoder_state_lock {encoder_state_mutex};
          if (!chosen_encoder) {
            return std::nullopt;
          }
          probed_under = advertised_plan_key(encoder_selection_info);
        }
        auto plan = advertised_plan_key(planned_encoder_selection_info());
        if (plan == probed_under) {
          return std::nullopt;
        }
        return probed_under + " -> " + plan;
      };
      if (config::video.linux_display.use_cage_compositor) {
        // labwc has to be started to probe at all, which the deferred cage probe does, so this never
        // probes. An encoder another plan probed, such as VA-API for Mirror Desktop while Steam Game
        // Mode held the mode, would keep advertising its codecs here, and the cage probe runs only
        // while no encoder is selected. Dropping it hands serverinfo the cage probe's cache, and the
        // cage probe itself when there is none.
        if (!plan_change()) {
          return auto_plan_refresh_e::current;
        }
        if (stream_active) {
          return auto_plan_refresh_e::deferred;
        }
        // Checked again under the encoder state lock, so a launch probe that lands in between keeps
        // the encoder it chose for this route.
        std::unique_lock encoder_state_lock {encoder_state_mutex, std::defer_lock};
        if (!encoder_state_lock.try_lock_for(2s)) {
          return auto_plan_refresh_e::deferred;
        }
        const auto plan = advertised_plan_key(planned_encoder_selection_info());
        if (!chosen_encoder || advertised_plan_key(encoder_selection_info) == plan) {
          return auto_plan_refresh_e::current;
        }
        BOOST_LOG(info) << "encoder_auto: the encoder plan moved to the private compositor ["sv
                        << advertised_plan_key(encoder_selection_info) << " -> "sv << plan
                        << "], so this host drops the encoder the other plan probed and advertises what "sv
                        << "the cage probe finds"sv;
        reset_encoder_probe_state_unlocked();
        return auto_plan_refresh_e::left_to_cage_probe;
      }
      if (!plan_change()) {
        // The plan is back where the encoder was probed, so a change that failed before is a new
        // change the next time the plan makes it.
        forget_failed_auto_plan_refresh();
        return auto_plan_refresh_e::current;
      }
      if (stream_active) {
        return auto_plan_refresh_e::deferred;
      }

      std::scoped_lock refresh_lock {auto_plan_refresh_mutex};
      const auto change = plan_change();
      if (!change) {
        forget_failed_auto_plan_refresh();
        return auto_plan_refresh_e::current;
      }
      if (auto_plan_refresh_failed_before(*change)) {
        return auto_plan_refresh_e::failed;
      }
      BOOST_LOG(info) << "encoder_auto: the encoder plan changed since the last probe ["sv << *change
                      << "], so this host probes again and advertises the codecs the next launch gets"sv;
      // A probe that fails puts the encoder it was replacing back, and the probe itself clears the
      // failed change it could have replaced.
      const bool probed = probe_encoders_impl(false, save_cache, true) == 0;
      // A probe that passed and still left the old plan behind would be run again by every request.
      if (!probed || plan_change()) {
        remember_failed_auto_plan_refresh(*change);
        BOOST_LOG(warning) << "encoder_auto: the probe for the new encoder plan ["sv << *change
                           << "] did not pass; this host keeps the codecs it advertised, and the next "sv
                           << "launch probes again"sv;
        return auto_plan_refresh_e::failed;
      }
      return auto_plan_refresh_e::reprobed;
#else
      (void) stream_active;
      (void) save_cache;
      return auto_plan_refresh_e::current;
#endif
    }
  }  // namespace

  auto_plan_refresh_e refresh_advertised_codecs_for_auto_plan(bool stream_active) {
    return refresh_advertised_codecs_for_auto_plan_impl(stream_active, true);
  }

  std::vector<std::string> selectable_encoder_backends() {
    std::vector<std::string> backends;
    backends.reserve(encoders.size() + 1);
    backends.emplace_back("auto");
    for (const auto *encoder : encoders) {
      backends.emplace_back(encoder->name);
    }
    return backends;
  }

  bool encoder_backend_selectable(std::string_view backend) {
    if (backend == "auto"sv) {
      return true;
    }
    return std::any_of(encoders.begin(), encoders.end(), [&](const auto *encoder) {
      return encoder->name == backend;
    });
  }

#ifdef __linux__
  static void refuse_for_kms_capability() {
    launch_failure::refuse(
      503,
      "kms_capture_needs_capability",
      "No video capture could start: this host is configured for KMS capture, but the Polaris "
      "binary does not hold CAP_SYS_ADMIN, so it cannot read a framebuffer.",
      "On the host, run sudo -H polaris --setup-host --enable-kms once and do what it prints, since it may ask for a new "
      "login first, then restart Polaris. The polaris-kms package keeps the capability across updates."
    );
  }

  static void refuse_for_missing_capture_sources() {
    launch_failure::refuse(
      503,
      "no_capture_backend",
      "No video capture backend works in the configured stream mode, so no encoder could be probed.",
      "Check the capture setting against the stream mode on the host; leaving capture unset lets "
      "Polaris pick one that works. The host Doctor names the missing protocol."
    );
  }
#endif

  bool refuse_launch_if_capture_unavailable(const capture_generation::identity_t &generation) {
#ifdef __linux__
    const bool exact_output_owned = !generation.exact_display_name.empty();
    if (platf::capture_request_satisfiable(generation.capture_backend, exact_output_owned)) {
      return false;
    }
    const auto requested = generation.capture_backend.empty() ? std::string {"auto"} : generation.capture_backend;
    // The two capture-side refusals the probe path already names stay the more specific answer.
    if (platf::kms_capture_refused_for_capability() &&
        (requested == "kms" || requested == "drm" || requested == "auto")) {
      refuse_for_kms_capability();
      return true;
    }
    if (platf::capture_sources_missing()) {
      refuse_for_missing_capture_sources();
      return true;
    }
    const auto mode_label = stream_display_policy::label_for_selection(generation.stream_mode);
    const auto mode = !mode_label.empty() ? mode_label :
                      generation.stream_mode.empty() ? std::string {"the configured stream mode"} : generation.stream_mode;
    const auto found = platf::selected_capture_backend();
    BOOST_LOG(error) << "Refusing launch: capture ["sv << requested << "] cannot capture anything in stream mode ["sv
                     << mode << "]; the capture sources found for it are ["sv
                     << (found.empty() ? std::string {"none"} : found) << ']';
    std::string message = "No video capture could start: this launch asks for " + requested +
                          " capture, and " + requested + " cannot capture anything in " + mode + " on this host.";
    if (requested == "wlr") {
      message += " wlr needs the wlroots capture protocols, which KDE and GNOME do not have, so there only "
                 "Private Stream can use it.";
    }
    launch_failure::refuse(
      503,
      "capture_backend_unavailable",
      message,
      "On the host, set Force a Specific Capture Method under Advanced to Autodetect, or pick a stream "
      "mode this capture method can serve, then launch again. The host Doctor shows what capture it found."
    );
    return true;
#else
    (void) generation;
    return false;
#endif
  }

  pyrowave_availability::route_e pyrowave_capture_route(const capture_generation::identity_t &generation) {
#if defined(__linux__) && defined(POLARIS_BUILD_PYROWAVE)
    const bool exact = !generation.exact_display_name.empty();
    // PyroWave's memory type is never CUDA, so dispatch never gives it NvFBC.
    const auto backend = platf::capture_backend_for_request(generation.capture_backend, exact, false);
    std::optional<pyrowave_availability::scanout_t> scanout;
    if (backend == "kms") {
      // The display the capture thread would open: its exact output when the generation owns one,
      // otherwise the configured output, found the way refresh_displays finds it.
      const auto &display_name = exact ? generation.exact_display_name : generation.requested_output_name;
      if (const auto fourcc = platf::kms_capture_scanout_fourcc(display_name)) {
        scanout = pyrowave_availability::scanout_t {
          pyrowave_encode::can_read_dmabuf_format(*fourcc),
          pyrowave_availability::is_fp16_fourcc(*fourcc),
        };
      }
    }
    // Asked only to tell a request PyroWave alone cannot use from one no codec can use.
    const auto encoder_backend = backend == "none" ?
                                   platf::capture_backend_for_request(generation.capture_backend, exact, true) :
                                   std::string {};
    return pyrowave_availability::classify_route(backend, encoder_backend, scanout);
#else
    (void) generation;
    return pyrowave_availability::route_e::unknown;
#endif
  }

  std::optional<pyrowave_availability::unavailable_t> pyrowave_unavailable() {
    pyrowave_availability::offer_facts_t facts;
#ifdef POLARIS_BUILD_PYROWAVE
    facts.built = true;
    facts.device = pyrowave_encode::available();
  #ifdef __linux__
    if (facts.device) {
      // The cheap question first. A mode with its own compositor is a launch that streams whatever
      // the desktop does, and when there is one nothing else here decides the answer.
      facts.private_mode_available = stream_display_policy::private_runtime_selection_available();
      if (!facts.private_mode_available) {
        facts.host_route = pyrowave_capture_route(current_capture_generation_identity());
      }
    }
  #endif
#endif
    return pyrowave_availability::unavailable(facts);
  }

  std::optional<launch_failure::record_t> pyrowave_capture_refusal(const capture_generation::identity_t &generation) {
    return pyrowave_availability::launch_refusal(pyrowave_capture_route(generation), generation.capture_backend);
  }

  std::optional<launch_failure::record_t> pyrowave_host_mode_refusal() {
    // The generation a launch that names no mode captures, the same one capabilities judges when no
    // private mode stands behind the offer.
    return pyrowave_capture_refusal(current_capture_generation_identity());
  }

  bool pyrowave_hdr_available() {
#if defined(__linux__) && defined(POLARIS_BUILD_PYROWAVE)
    return pyrowave_encode::hdr_available();
#else
    return false;
#endif
  }

  std::vector<std::pair<std::string_view, std::array<bool, 3>>> yuv444_encoders() {
    std::vector<std::pair<std::string_view, std::array<bool, 3>>> listed;
    listed.reserve(encoders.size());
    for (const auto *encoder : encoders) {
      std::array<bool, 3> codecs {false, false, false};
      // The flags the probe reads: YUV444_SUPPORT before it tries 4:4:4 at all, and H264_ONLY and
      // NO_AV1 before it tries HEVC or AV1 with the codec settings on Auto. An H264_ONLY encoder can
      // still pass HEVC when HEVC Support forces it; the probe's own result says so when it does.
      if (encoder->flags & YUV444_SUPPORT) {
        codecs[0] = true;
        codecs[1] = !(encoder->flags & H264_ONLY);
        codecs[2] = !(encoder->flags & (H264_ONLY | NO_AV1));
      }
      listed.emplace_back(encoder->name, codecs);
    }
    return listed;
  }

  std::optional<launch_failure::record_t> pyrowave_session_capture_refusal() {
    // The generation capture() will take, chosen the way it chooses it.
    auto generation = proc::proc.capture_generation;
    if (generation.empty()) {
      generation = current_capture_generation_identity();
    }
    return pyrowave_capture_refusal(generation);
  }

  void note_launch_refused_by_probe(bool against_private_compositor) {
#ifdef __linux__
    if (platf::kms_capture_refused_for_capability()) {
      refuse_for_kms_capability();
      return;
    }
    if (platf::capture_sources_missing()) {
      refuse_for_missing_capture_sources();
      return;
    }
#endif
    std::string message = against_private_compositor ?
                            "No video encoder could start against the private stream compositor." :
                            "No video encoder could start on this host.";
    const auto detail = nvenc_fallback_detail(
      encoder_selection_info.preferred_encoder,
      encoder_selection_info.selected_encoder,
      encoder_selection_info.driver_version
    );
    if (!detail.empty()) {
      message += " " + detail;
    }
    launch_failure::refuse(
      503,
      "encoder_probe_failed",
      message,
      against_private_compositor ?
        "On NVIDIA, set the launch mode to Private Stream (GPU-native), or set "
        "linux_prefer_gpu_native_capture = enabled on the host, and retry. The host Doctor's "
        "Encoder row says which encoder was tried and why it failed." :
        "Check the host Doctor's Encoder and Capture rows; they say which encoder was tried and "
        "why it failed. If this mode captures a real display, make sure one is connected and on."
    );
  }

  bool active_encoder_withholds_hdr() {
#if defined(__linux__) && defined(POLARIS_BUILD_VULKAN)
    std::shared_lock encoder_state_lock {encoder_state_mutex};
    return chosen_encoder == &vulkan && encoder_selection_info.vulkan_withholds_hdr;
#else
    return false;
#endif
  }

  bool active_encoder_withholds_hdr_for_explicit_vulkan() {
#if defined(__linux__) && defined(POLARIS_BUILD_VULKAN)
    std::shared_lock encoder_state_lock {encoder_state_mutex};
    return chosen_encoder == &vulkan && encoder_selection_info.vulkan_withholds_hdr &&
           encoder_selection_info.mode == "explicit";
#else
    return false;
#endif
  }

  std::string av1_announce_refusal(int configured_av1_mode, const encoder_selection_info_t &selection) {
    if (configured_av1_mode == 1) {
      return "The client asked for AV1, and AV1 Support is set to never advertise it (av1_mode = 1), "
             "so this stream is refused.";
    }
    if (selection.selected_encoder == "vulkan" && selection.policy == "amd_gamescope_vulkan_ram") {
      // #635: the launch cannot refuse this by name, because the client picks its codec at ANNOUNCE.
      return "The client asked for AV1, and on AMD Gamescope Stream Auto encodes with Vulkan Video, "
             "which carries no AV1, so this stream is refused. The client picked AV1 from the codecs "
             "the host offered before the launch, as a launch that switches into Gamescope Stream "
             "from another mode does. av1_mode = 2 keeps VA-API and AV1 on Gamescope Stream.";
    }
    if (!selection.selected_encoder.empty()) {
      return "The client asked for AV1, and the encoder this host selected, " + selection.selected_encoder +
             ", offers no AV1, so this stream is refused.";
    }
    return "The client asked for AV1, and this host advertises no AV1, so this stream is refused.";
  }

  void note_launch_refused_for_hdr(bool encoder_chosen_for_launch) {
    // The probe passed, so "no encoder could start" would send someone looking for a fault that is
    // not there. A launch reaches this with codecs another encoder advertised, which is how a launch
    // that switches to Gamescope Stream for itself asks Vulkan Video for HDR.
    if (active_encoder_withholds_hdr_for_explicit_vulkan() && encoder_chosen_for_launch) {
      // A launch that picks Vulkan Video for itself writes it where polaris.conf's encoder lives until
      // teardown, so the plan reads it as explicit. The host may be on Auto or VA-API.
      launch_failure::refuse(
        503,
        "encoder_offers_no_hdr",
        "This launch asks for HDR with Vulkan Video chosen for it, which offers no HDR on Gamescope "
        "Stream: it reads each frame through system memory as 8-bit.",
        "Launch without HDR, or choose another encoder for this launch. VA-API can upload negotiated "
        "packed RGB10 on this portal route, but HDR capture and playback on this route are not proven."
      );
      return;
    }
    if (active_encoder_withholds_hdr_for_explicit_vulkan()) {
      launch_failure::refuse(
        503,
        "encoder_offers_no_hdr",
        "This launch asks for HDR, and this host is set to encoder = vulkan, which offers no HDR on "
        "Gamescope Stream: it reads each frame through system memory as 8-bit.",
        "Launch without HDR. encoder = vaapi keeps VA-API on Gamescope Stream. VA-API can upload "
        "negotiated packed RGB10, but HDR capture and playback on this route are not proven."
      );
      return;
    }
    if (active_encoder_withholds_hdr()) {
      launch_failure::refuse(
        503,
        "encoder_offers_no_hdr",
        "This launch asks for HDR, and on Gamescope Stream Auto encodes with Vulkan Video, which offers "
        "no HDR there: it reads each frame through system memory as 8-bit.",
        // The packed RAM upload preserves RGB10; physical HDR on this portal route
        // still requires validation, so this refusal does not promise it from VA-API.
        "Launch without HDR. hevc_mode = 3 or encoder = vaapi keeps VA-API on Gamescope Stream. "
        "VA-API can upload negotiated packed RGB10, but HDR capture and playback on this route are not proven."
      );
      return;
    }
    const auto encoder = active_encoder_name();
    launch_failure::refuse(
      503,
      "encoder_offers_no_hdr",
      "This launch asks for HDR, and the encoder this host selected for it, " +
        (encoder.empty() ? std::string {"its encoder"} : encoder) + ", offers no HDR profile.",
      "Launch without HDR, or check the host Doctor's Encoder row and the HEVC and AV1 Support settings."
    );
  }

  std::string active_encoder_name() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    if (!chosen_encoder) {
      return {};
    }

    return std::string(chosen_encoder->name);
  }

  std::string nvenc_fallback_detail(
    std::string_view preferred_encoder,
    std::string_view selected_encoder,
    std::string_view driver_version
  ) {
    return nvenc_fallback_detail_impl(preferred_encoder, selected_encoder, driver_version);
  }

  encoder_selection_info_t active_encoder_selection_info() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    if (!encoder_selection_info.mode.empty()) {
      return encoder_selection_info;
    }

    auto info = planned_encoder_selection_info();
    if (chosen_encoder) {
      if (info.gpu_driver == "nvidia") {
        info.driver_version = current_nvidia_driver_version();
      }
      finalize_encoder_selection_info(info, chosen_encoder->name);
    }
    return info;
  }

  platf::mem_type_e active_encoder_mem_type() {
    std::shared_lock encoder_state_lock {encoder_state_mutex};

    if (!chosen_encoder || !chosen_encoder->platform_formats) {
      return platf::mem_type_e::unknown;
    }

    return chosen_encoder->platform_formats->dev_type;
  }

  bool active_encoder_requires_gpu_native_capture() {
    switch (active_encoder_mem_type()) {
      case platf::mem_type_e::cuda:
      case platf::mem_type_e::vaapi:
      case platf::mem_type_e::vulkan:
        return true;
      default:
        return false;
    }
  }

  bool main10_probe_is_authoritative(std::string_view capture, std::string_view stream_mode) {
#ifdef __linux__
    return !(stream_display_policy::canonical_capture_backend(capture) == "portal" &&
             stream_mode == stream_display_policy::k_gamescope_stream);
#else
    (void) capture;
    (void) stream_mode;
    return true;
#endif
  }

  bool automatic_encoder_prefers_gpu_native_capture() {
#ifdef __linux__
    if (!config::video.encoder.empty()) {
      return false;
    }

    const auto plan = planned_encoder_selection_info();
    if (plan.policy != "amd_private_vulkan_live_probe") {
      return false;
    }

    std::shared_lock encoder_state_lock {encoder_state_mutex};
    return !chosen_encoder || chosen_encoder->name == "vulkan"sv;
#else
    return false;
#endif
  }

  bool active_encoder_runtime_supports_config(const config_t &config) {
    std::shared_lock encoder_state_lock {encoder_state_mutex};
    auto runtime_failure = util::fail_guard([] { successful_probe.invalidate(); });

    if (!chosen_encoder || !chosen_encoder->platform_formats) {
      return false;
    }

    const auto output_name {display_device::map_output_name(config::video.output_name)};
    std::shared_ptr<platf::display_t> disp;
    reset_display(disp, chosen_encoder->platform_formats->dev_type, output_name, config);
    if (!disp) {
      return false;
    }

    const auto &codec = chosen_encoder->codec_from_config(config);
    if (!codec[encoder_t::PASSED] || !disp->is_codec_supported(codec.name, config)) {
      return false;
    }

    const bool supported = validate_config(disp, *chosen_encoder, config) >= 0;
    if (supported) runtime_failure.disable();
    return supported;
  }

  bool active_encoder_runtime_supports_live_gpu_capture(const config_t &config) {
    std::shared_lock encoder_state_lock {encoder_state_mutex};
    auto runtime_failure = util::fail_guard([] { successful_probe.invalidate(); });

    if (!chosen_encoder || !chosen_encoder->platform_formats) {
      return false;
    }

    const auto output_name {display_device::map_output_name(config::video.output_name)};
    std::shared_ptr<platf::display_t> disp;
    reset_display(disp, chosen_encoder->platform_formats->dev_type, output_name, config);
    if (!disp) {
      return false;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
      bool cursor = false;
      int timeout_count = 0;
      std::shared_ptr<platf::img_t> captured_img;

      auto pull_free_image_cb = [&disp](std::shared_ptr<platf::img_t> &img_out) -> bool {
        img_out = disp->alloc_img();
        return static_cast<bool>(img_out);
      };

      auto push_captured_image_cb = [&](std::shared_ptr<platf::img_t> &&img, bool frame_captured) -> bool {
        if (frame_captured) {
          captured_img = std::move(img);
          return false;
        }

        return ++timeout_count < 3;
      };

      const auto status = disp->capture(push_captured_image_cb, pull_free_image_cb, &cursor);
      if (!captured_img) {
        BOOST_LOG(debug) << "Live GPU capture probe did not receive a frame on attempt "sv
                         << (attempt + 1)
                         << "; capture status="sv << static_cast<int>(status);
        if (status == platf::capture_e::reinit && attempt == 0) {
          continue;
        }
        return false;
      }

      const auto &metadata = captured_img->frame_metadata;
      const bool gpu_native =
        metadata.transport == platf::frame_transport_e::dmabuf &&
        metadata.residency == platf::frame_residency_e::gpu;

      if (!gpu_native) {
        BOOST_LOG(debug)
          << "Live GPU capture probe fell back to transport="sv << platf::from_frame_transport(metadata.transport)
          << " residency="sv << platf::from_frame_residency(metadata.residency)
          << " format="sv << platf::from_frame_format(metadata.format);
        return false;
      }

      auto frame = make_frame(std::move(captured_img));
      auto encode_device = make_encode_device(*disp, *chosen_encoder, config);
      if (!encode_device) {
        successful_probe.invalidate();
        BOOST_LOG(debug) << "Live GPU capture probe could not create an encode device for conversion validation"sv;
        return false;
      }

      auto session = make_encode_session(disp, *chosen_encoder, config, frame.width, frame.height, std::move(encode_device));
      if (!session) {
        BOOST_LOG(debug) << "Live GPU capture probe could not create an encode session for conversion validation"sv;
        return false;
      }

      if (session->convert(frame)) {
        successful_probe.invalidate();
        BOOST_LOG(debug) << "Live GPU capture probe received a DMA-BUF frame but conversion failed"sv;
        return false;
      }

      runtime_failure.disable();
      return true;
    }

    return false;
  }

#ifdef POLARIS_TESTS
  std::vector<int> encode_and_destroy_avcodec_session_for_tests(
    avcodec_ctx_t context,
    std::unique_ptr<platf::avcodec_encode_device_t> device,
    std::size_t frame_count
  ) {
    // Exercise the real submission path and destructor without creating a
    // display or opening a hardware device. Tests own the codec-call boundary.
    auto converter = std::make_unique<encode_device_frame_converter_t<platf::avcodec_encode_device_t>>(
      "lifecycle-test", std::move(device), conversion_request_t {}
    );
    avcodec_encode_session_t session {std::move(context), std::move(converter), {}, 0, false};
    auto mailbox = std::make_shared<safe::mail_raw_t>();
    auto packets = mailbox->queue<packet_t>(mail::video_packets);
    std::vector<int> results;
    for (std::size_t index = 0; index < frame_count; ++index) {
      results.push_back(encode_avcodec(index, session, packets, stream_packets::destination_t {}, std::nullopt));
    }
    return results;
  }

  int convert_with_encode_device_for_tests(std::unique_ptr<platf::avcodec_encode_device_t> device, frame_t &frame) {
    encode_device_frame_converter_t<platf::avcodec_encode_device_t> converter {
      "convert-test", std::move(device), conversion_request_t {}
    };
    return converter.convert(frame, conversion_request_t {});
  }

  void end_stream_encoder_cannot_serve_for_tests(const safe::mail_t &mail) {
    end_stream_encoder_cannot_serve(mail);
  }

  void reset_capture_display_for_tests(const safe::mail_t &mail, const config_t &config,
    const stream_packets::destination_t &destination, const display_open_t &open,
    bool capture_after_open, const std::function<void()> &before_shutdown) {
    const auto previous_open = display_open_test_hook;
    const auto previous_terminal = capture_terminal_test_hook;
    display_open_test_hook = &open;
    capture_terminal_test_hook = before_shutdown ? &before_shutdown : nullptr;
    auto restore = util::fail_guard([&] {
      display_open_test_hook = previous_open;
      capture_terminal_test_hook = previous_terminal;
    });
    const capture_failure_owner_t owner {mail, destination};
    std::shared_ptr<platf::display_t> display;
#ifdef __linux__
    session_media::pending_start_owner_scope_t owner_scope {destination.capture_owner_tag()};
#endif
    if (reset_display(display, platf::mem_type_e::system, config.capture_generation.exact_display_name, config, &owner)) return;
    if (capture_after_open && display) {
      bool cursor = false;
      capture_owned_display(display, [](std::shared_ptr<platf::img_t> &&, bool) { return false; },
        [](std::shared_ptr<platf::img_t> &) { return false; }, &cursor, config, owner);
    }
  }

  void capture_thread_for_tests(const std::vector<capture_subscriber_for_tests_t> &subscribers,
    const display_open_t &open, const std::function<void()> &before_shutdown) {
    const auto previous_open = display_open_test_hook;
    const auto previous_terminal = capture_terminal_test_hook;
    display_open_test_hook = &open;
    capture_terminal_test_hook = before_shutdown ? &before_shutdown : nullptr;
    auto restore = util::fail_guard([&] {
      display_open_test_hook = previous_open;
      capture_terminal_test_hook = previous_terminal;
    });
    auto queue = std::make_shared<safe::queue_t<capture_ctx_t>>(30);
    for (const auto &subscriber : subscribers) {
      queue->raise(capture_ctx_t {subscriber.images, subscriber.config, subscriber.destination, subscriber.mail});
    }
    sync_util::sync_t<std::weak_ptr<platf::display_t>> display_wp;
    safe::signal_t reinit_event;
    safe::signal_t reinit_request_event;
    // Its own thread, as start_capture_async runs it, so its priority and owner scopes stay there.
    std::thread {captureThread, queue, std::ref(display_wp), std::ref(reinit_event),
                 std::ref(reinit_request_event), std::cref(software)}.join();
  }

  void encode_synchronized_display_for_tests(const safe::mail_t &mail, config_t config,
                                              const std::shared_ptr<platf::display_t> &display) {
    const display_open_t open = [&](auto, const auto &, const auto &, auto &) { return display; };
    const auto previous = std::exchange(display_open_test_hook, &open);
    auto restore = util::fail_guard([&] { display_open_test_hook = previous; });
    config.capture_generation.exact_display_name = "synthetic-sync-display";
    safe::signal_t joined;
    encode_session_ctx_queue_t queue {1};
    queue.raise(sync_session_ctx_t {
      &joined, mail->event<bool>(mail::shutdown), mail->queue<packet_t>(mail::video_packets),
      mail->event<bool>(mail::idr), mail->event<hdr_info_t>(mail::hdr), mail->event<input::touch_port_t>(mail::touch_port),
      std::move(config), 1, {}, mail
    });
    std::vector<std::unique_ptr<sync_session_ctx_t>> contexts;
    std::vector<std::string> names;
    int index = 0;
    encode_run_sync(contexts, queue, names, index);
  }

  bool retire_front_sync_session_for_tests(const std::vector<std::pair<safe::mail_t, safe::signal_t *>> &sessions) {
    std::vector<std::unique_ptr<sync_session_ctx_t>> synced_session_ctxs;
    encode_session_ctx_queue_t encode_session_ctx_queue {30};
    for (const auto &session : sessions) {
      sync_session_ctx_t ctx {};
      ctx.join_event = session.second;
      ctx.shutdown_event = session.first->event<bool>(mail::shutdown);
      ctx.frame_nr = 1;
      ctx.mail = session.first;
      synced_session_ctxs.emplace_back(std::make_unique<sync_session_ctx_t>(std::move(ctx)));
    }
    return retire_front_sync_session(synced_session_ctxs, encode_session_ctx_queue) == encode_e::reinit;
  }

  void encode_published_display_for_tests(const safe::mail_t &mail, config_t config,
                                          const std::shared_ptr<platf::display_t> &display,
                                          const stream_packets::destination_t &channel_data) {
    encode_published_display_for_tests(mail, std::move(config), display, channel_data,
                                       std::make_shared<img_event_t::element_type>());
  }

  void with_after_convert_observer_for_tests(const std::function<void()> &observer,
                                             const std::function<void()> &body) {
    const auto previous = after_convert_test_hook;
    after_convert_test_hook = &observer;
    auto restore = util::fail_guard([previous] { after_convert_test_hook = previous; });
    body();
  }

  bool with_software_h264_for_tests(const std::function<void()> &body) {
    // The real software encoder (libx264), selected as a probe would select it, for this body only.
    const auto previous_encoder = chosen_encoder;
    const bool previous_passed = software.h264[encoder_t::PASSED];
    software.h264[encoder_t::PASSED] = true;
    chosen_encoder = &software;
    auto restore = util::fail_guard([previous_encoder, previous_passed] {
      chosen_encoder = previous_encoder;
      software.h264[encoder_t::PASSED] = previous_passed;
    });
    if (software.h264.name.empty()) return false;
    body();
    return true;
  }

  void encode_published_display_for_tests(const safe::mail_t &mail, config_t config,
                                          const std::shared_ptr<platf::display_t> &display,
                                          const stream_packets::destination_t &channel_data,
                                          const img_event_t &images) {
    // What the capture thread publishes, without a capture thread: its display and signals that
    // are never raised. The images are whatever the test raises, as the capture thread would.
    capture_thread_async_ctx_t capture_ctx {};
    capture_ctx.display_wp = display;
    int frame_nr = 1;
    encode_published_displays(frame_nr, mail, images, config, capture_ctx, channel_data,
                              mail->queue<packet_t>(mail::video_packets));
  }

  int hevc_profile_for_input_for_tests(int bit_depth, int chroma_sampling_type) {
    return hevc_profile_for_input(bit_depth, chroma_sampling_type);
  }

  bool write_driver_version_cache_for_tests(
    const std::filesystem::path &cache_path,
    const std::filesystem::path &binary_path,
    std::string_view binary_mtime,
    std::string_view driver_version
  ) {
    return write_driver_version_cache(cache_path, binary_path, binary_mtime, driver_version);
  }

  std::string parse_nvidia_driver_version_for_tests(std::string_view reported) {
    return parse_nvidia_driver_version(reported);
  }

  std::string read_driver_version_cache_for_tests(
    const std::filesystem::path &cache_path,
    const std::filesystem::path &binary_path,
    std::string_view binary_mtime
  ) {
    return read_driver_version_cache(cache_path, binary_path, binary_mtime);
  }

  bool write_encoder_probe_cache_for_tests(
    const std::filesystem::path &cache_path,
    std::string_view driver_version,
    std::string_view topology,
    std::string_view encoder_name,
    const codec_capability_state_t &capability_state
  ) {
    return save_encoder_cache(cache_path, driver_version, topology, encoder_name, capability_state);
  }

  encoder_probe_cache_snapshot_t read_encoder_probe_cache_for_tests(
    const std::filesystem::path &cache_path,
    std::string_view current_driver,
    std::string_view current_topology
  ) {
    auto cached_entry = load_encoder_cache(cache_path, current_driver, current_topology);
    return {
      std::move(cached_entry.encoder_name),
      cached_entry.capability_state,
      cached_entry.has_capability_data
    };
  }

  void finalize_encoder_selection_info_for_tests(
    encoder_selection_info_t &info,
    std::string_view selected_encoder
  ) {
    finalize_encoder_selection_info(info, selected_encoder);
  }

  int validate_avcodec_probe_packet_for_tests(const AVPacket *packet, AVCodecID codec, std::string_view encoder_name) {
    return validate_avcodec_probe_packet(packet, codec, encoder_name);
  }

  int probe_encoders_with_hooks_for_tests(
    const probe_reuse::identity_t &identity,
    const std::function<bool(encoder_t &, bool)> &validate
  ) {
    return probe_encoders_with_hooks_for_tests(identity, validate, {});
  }

  int probe_encoders_with_hooks_for_tests(
    const probe_reuse::identity_t &identity,
    const std::function<bool(encoder_t &, bool)> &validate,
    std::string_view gpu_driver
  ) {
    const probe_test_hooks_t hooks {identity, validate, std::string {gpu_driver}};
    const auto previous = probe_test_hooks;
    probe_test_hooks = &hooks;
    auto restore = util::fail_guard([previous] { probe_test_hooks = previous; });
    return probe_encoders(true, false);
  }

  encoder_selection_info_t planned_encoder_selection_info_for_tests(std::string_view gpu_driver) {
    const probe_test_hooks_t hooks {{}, {}, std::string {gpu_driver}};
    const auto previous = probe_test_hooks;
    probe_test_hooks = &hooks;
    auto restore = util::fail_guard([previous] { probe_test_hooks = previous; });
    return planned_encoder_selection_info();
  }

  auto_plan_refresh_e refresh_advertised_codecs_for_auto_plan_with_hooks_for_tests(
    const probe_reuse::identity_t &identity,
    const std::function<bool(encoder_t &, bool)> &validate,
    std::string_view gpu_driver,
    bool stream_active
  ) {
    const probe_test_hooks_t hooks {identity, validate, std::string {gpu_driver}};
    const auto previous = probe_test_hooks;
    probe_test_hooks = &hooks;
    auto restore = util::fail_guard([previous] { probe_test_hooks = previous; });
    return refresh_advertised_codecs_for_auto_plan_impl(stream_active, false);
  }

  std::string encoder_probe_settings_for_tests(const config::video_t &settings) {
    return encoder_probe_settings(settings);
  }

  std::string current_encoder_topology_key_for_tests() {
    return current_encoder_topology_key();
  }

  std::chrono::milliseconds reset_display_retry_delay_for_tests(int attempt) {
    return reset_display_retry_delay(attempt);
  }

  bool capture_fallback_allowed_for_tests(std::string_view requested_display_name) {
    return capture_fallback_allowed(requested_display_name);
  }

  bool display_switch_allowed_for_exact_capture_for_tests(std::string_view exact_display_name) {
    return display_switch_allowed_for_exact_capture(exact_display_name);
  }

  bool capture_generations_match_for_tests(
    const capture_generation::identity_t &active,
    const capture_generation::identity_t &incoming
  ) {
    return capture_generations_match(active, incoming);
  }

  bool publish_capture_backend_for_tests(
    const config_t &config,
    const platf::capture_route_t &route,
    bool &published,
    std::optional<stream_stats::capture_source_t> &reported_source
  ) {
    auto publication = capture_backend_publication(config, route);
    publication.published = published;
    publish_capture_backend(publication, reported_source);
    published = publication.published;
    return published;
  }

  bool publish_capture_backend_for_tests(const config_t &config, const platf::capture_route_t &route, bool &published) {
    std::optional<stream_stats::capture_source_t> reported_source;
    return publish_capture_backend_for_tests(config, route, published, reported_source);
  }

  bool publish_capture_backend_for_tests(
    const config_t &config,
    const platf::capture_route_t &route,
    bool &published,
    std::optional<stream_stats::capture_source_t> &reported_source,
    std::string &reported_pyrowave_route
  ) {
    auto publication = capture_backend_publication(config, route);
    publication.published = published;
    publish_capture_backend(publication, reported_source, &reported_pyrowave_route);
    published = publication.published;
    return published;
  }

  void record_pyrowave_route_for_tests(const config_t &config, std::string_view route, std::string &reported) {
    record_pyrowave_route(config, route, reported);
  }

  std::optional<std::string> pyrowave_route_of_a_host_frame_for_tests(const config_t &config) {
#ifdef POLARIS_BUILD_PYROWAVE
    if (!pyrowave_encode::available()) {
      return std::nullopt;
    }
    constexpr auto range = pyrowave_encode::dynamic_range_e::sdr;
    auto codec = pyrowave_encode::make_session(config.width, config.height, pyrowave_encode::chroma_e::yuv420, range);
    if (!codec) {
      return std::string {};
    }
    // The session the host builds for a PyroWave stream, held the way the encode loop holds it.
    const std::unique_ptr<encode_session_t> session =
      std::make_unique<pyrowave_encode_session_t>(std::move(codec), config.framerate, config.bitrate, range);

    // One grey frame in host memory, the way shared memory capture hands one over.
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(config.width) * config.height * 4, 0x80);
    auto img = std::make_shared<platf::img_t>();
    img->data = pixels.data();
    img->width = config.width;
    img->height = config.height;
    img->pixel_pitch = 4;
    img->row_pitch = config.width * 4;
    frame_t frame {img};
    if (session->convert(frame) != 0) {
      return std::string {};
    }

    std::string reported;
    record_pyrowave_route(config, *session, reported);
    return reported;
#else
    (void) config;
    return std::nullopt;
#endif
  }

  void record_capture_source_for_tests(
    const config_t &config,
    const frame_t &frame,
    std::optional<stream_stats::capture_source_t> &reported_source
  ) {
    record_capture_source(config, frame, reported_source);
  }

  capture_epoch_for_tests_t open_capture_epoch_for_tests(
    const platf::display_t &disp,
    std::uint64_t capture_generation_id,
    const std::vector<std::pair<std::shared_ptr<platf::img_t>, bool>> &pushes
  ) {
    auto epoch = open_capture_epoch(disp, capture_generation_id);
    for (const auto &[img, frame_captured] : pushes) {
      stamp_new_source_image(epoch, img.get(), frame_captured);
    }
    return {epoch.epoch_id, epoch.route, epoch.proof};
  }

  struct capture_epoch_stepper_for_tests_t::epoch_t {
    epoch_t(const platf::display_t &disp, std::uint64_t capture_generation_id, std::shared_ptr<vrr_clock::system_t> retained):
        clocks {std::move(retained)},
        value {open_capture_epoch(disp, capture_generation_id, clocks ? clocks.get() : production_epoch_clocks())} {
    }

    /// Declared first: initialised before the epoch reads it, destroyed after the epoch (and the
    /// authority it published) is closed. Null means the production kernel clocks.
    std::shared_ptr<vrr_clock::system_t> clocks;
    capture_epoch_t value;
  };

  capture_epoch_stepper_for_tests_t::capture_epoch_stepper_for_tests_t(
    const platf::display_t &disp,
    std::uint64_t capture_generation_id
  ):
      epoch_ {std::make_unique<epoch_t>(disp, capture_generation_id, nullptr)} {
  }

  namespace {
    std::shared_ptr<vrr_clock::system_t> require_test_clocks(std::shared_ptr<vrr_clock::system_t> clocks) {
      if (!clocks) throw std::invalid_argument {"capture_epoch_stepper_for_tests_t needs non-null clocks"};
      return clocks;
    }
  }  // namespace

  capture_epoch_stepper_for_tests_t::capture_epoch_stepper_for_tests_t(
    const platf::display_t &disp,
    std::uint64_t capture_generation_id,
    std::shared_ptr<vrr_clock::system_t> clocks
  ):
      epoch_ {std::make_unique<epoch_t>(disp, capture_generation_id, require_test_clocks(std::move(clocks)))} {
  }

  capture_epoch_stepper_for_tests_t::~capture_epoch_stepper_for_tests_t() = default;

  capture_epoch_for_tests_t capture_epoch_stepper_for_tests_t::opened() const {
    return {epoch_->value.epoch_id, epoch_->value.route, epoch_->value.proof};
  }

  void capture_epoch_stepper_for_tests_t::push(platf::img_t &img, bool frame_captured) {
    stamp_new_source_image(epoch_->value, &img, frame_captured);
  }

  std::uint64_t capture_epoch_stepper_for_tests_t::baseline_changes() const {
    return epoch_->value.source_state.baseline_changes;
  }

  void reset_pooled_image_for_tests(platf::img_t &img) {
    reset_pooled_image(img);
  }

  std::uint64_t allocate_capture_identity_for_tests(std::atomic<std::uint64_t> &allocator) {
    return allocate_capture_identity(allocator);
  }

  void stamp_seeded_epoch_for_tests(
    std::uint64_t epoch_id,
    std::uint64_t capture_generation_id,
    std::uint64_t next_sequence,
    const std::vector<std::pair<std::shared_ptr<platf::img_t>, bool>> &pushes
  ) {
    capture_epoch_t epoch;
    epoch.epoch_id = epoch_id;
    epoch.capture_generation_id = capture_generation_id;
    epoch.next_sequence = next_sequence;
    for (const auto &[img, frame_captured] : pushes) {
      stamp_new_source_image(epoch, img.get(), frame_captured);
    }
  }

  std::size_t record_accepted_captures_for_tests(
    const config_t &config,
    const std::vector<platf::image_provenance_t> &accepted
  ) {
    accepted_capture_t consumer;
    std::size_t recorded = 0;
    for (const auto &provenance : accepted) {
      if (consumer.record(config, provenance)) ++recorded;
    }
    return recorded;
  }

  struct accepted_capture_consumer_for_tests_t::state_t {
    accepted_capture_t consumer;
  };

  accepted_capture_consumer_for_tests_t::accepted_capture_consumer_for_tests_t():
      state {std::make_unique<state_t>()} {
  }

  accepted_capture_consumer_for_tests_t::~accepted_capture_consumer_for_tests_t() = default;

  bool accepted_capture_consumer_for_tests_t::record(const config_t &config, const platf::image_provenance_t &provenance) {
    return state->consumer.record(config, provenance);
  }

  bool accepted_capture_consumer_for_tests_t::retry(const config_t &config) {
    return state->consumer.retry(config);
  }

  bool accepted_capture_consumer_for_tests_t::has_pending() const {
    return state->consumer.pending.has_value();
  }

#ifdef __linux__
  std::shared_ptr<platf::img_t> clone_compat_image_for_conversion_for_tests(const frame_t &frame) {
    return clone_compat_image_for_conversion(frame);
  }
#endif

  #ifdef __linux__
  capture_generation::request_context_t capture_request_for_session_for_tests(const capture_generation::identity_t &generation) {
    return capture_request_for_session(generation);
  }
  #endif

  std::optional<int> find_display_index_for_tests(
    const std::vector<std::string> &display_names,
    std::string_view requested_display_name
  ) {
    return find_display_index(display_names, requested_display_name);
  }

  int refresh_display_selection_for_tests(std::vector<std::string> previous, int previous_index,
                                         std::string requested, const std::vector<std::string> &enumerated) {
    const auto saved = display_enumeration_override;
    auto restore = util::fail_guard([&] { display_enumeration_override = saved; });
    display_enumeration_override = &enumerated;
    config_t config {};
    config.capture_generation.requested_output_name = std::move(requested);
    refresh_displays(platf::mem_type_e::unknown, previous, previous_index, &config);
    return previous_index;
  }

  std::optional<int> clamp_display_index_for_tests(int requested_index, std::size_t display_count) {
    return clamp_display_index(requested_index, display_count);
  }

  bool hdr_metadata_is_usable_for_tests(const SS_HDR_METADATA &metadata) {
    return hdr_metadata_is_usable(metadata);
  }

  int software_frame_input_linesize_for_tests(
    int row_pitch,
    int pixel_pitch,
    int image_width,
    int frame_width,
    int av_pixel_format
  ) {
    platf::img_t img;
    img.row_pitch = row_pitch;
    img.pixel_pitch = pixel_pitch;
    img.width = image_width;

    AVFrame frame {};
    frame.width = frame_width;
    frame.format = av_pixel_format;

    return software_frame_input_linesize(img, &frame);
  }

  bool should_apply_nvenc_split_encode_mode_for_tests(
    std::string_view encoder_name,
    std::string_view codec_name
  ) {
    return should_apply_nvenc_split_encode_mode(encoder_name, codec_name);
  }

  int nvenc_split_encode_mode_value_for_tests(nvenc::nvenc_split_encode_mode mode) {
    return nvenc_split_encode_mode_value(mode);
  }

  std::optional<int> nvenc_split_encode_mode_option_value_for_tests(
    std::string_view encoder_name,
    std::string_view codec_name,
    nvenc::nvenc_split_encode_mode mode
  ) {
    return nvenc_split_encode_mode_option_value(encoder_name, codec_name, mode);
  }

  nvenc_split_encode_mode_decision_t nvenc_split_encode_mode_decision_for_tests(
    std::string_view encoder_name,
    std::string_view codec_name,
    nvenc::nvenc_split_encode_mode mode,
    bool has_private_option
  ) {
    const auto decision = decide_nvenc_split_encode_mode(encoder_name, codec_name, mode, has_private_option);

    switch (decision.decision) {
      case split_encode_action_e::unsupported_encoder_or_codec:
        return {
          nvenc_split_encode_mode_decision_e::unsupported_encoder_or_codec,
          decision.ffmpeg_value,
          decision.should_warn
        };
      case split_encode_action_e::disabled:
        return {
          nvenc_split_encode_mode_decision_e::disabled,
          decision.ffmpeg_value,
          decision.should_warn
        };
      case split_encode_action_e::missing_ffmpeg_option:
        return {
          nvenc_split_encode_mode_decision_e::missing_ffmpeg_option,
          decision.ffmpeg_value,
          decision.should_warn
        };
      case split_encode_action_e::apply:
        return {
          nvenc_split_encode_mode_decision_e::apply,
          decision.ffmpeg_value,
          decision.should_warn
        };
    }

    return {
      nvenc_split_encode_mode_decision_e::disabled,
      std::nullopt,
      false
    };
  }
#endif

}  // namespace video
