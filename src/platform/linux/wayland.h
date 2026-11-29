/**
 * @file src/platform/linux/wayland.h
 * @brief Declarations for Wayland capture.
 */
#pragma once

// standard includes
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <optional>
#include <sys/types.h>
#include <string>
#include <string_view>
#include <vector>

#ifdef POLARIS_BUILD_WAYLAND
  #include <ext-image-capture-source-v1.h>
  #include <ext-image-copy-capture-v1.h>
  #include <linux-dmabuf-unstable-v1.h>
  #include <wlr-screencopy-unstable-v1.h>
  #include <xdg-output-unstable-v1.h>
#endif

struct gbm_bo;
struct gbm_device;

// local includes
#include "graphics.h"
#include "output_layout.h"
#include "wlgrab_timing.h"

namespace wl {
  class output_registry_state_t {
  public:
    void add_output(std::uint32_t id) {
      if (std::find(output_ids.begin(), output_ids.end(), id) == output_ids.end()) {
        output_ids.emplace_back(id);
      }
      topology_dirty = true;
    }

    bool remove_global(std::uint32_t id) {
      auto it = std::find(output_ids.begin(), output_ids.end(), id);
      if (it == output_ids.end()) {
        return false;
      }

      output_ids.erase(it);
      topology_dirty = true;
      return true;
    }

    bool has_output(std::uint32_t id) const {
      return std::find(output_ids.begin(), output_ids.end(), id) != output_ids.end();
    }

    bool output_topology_dirty() const {
      return topology_dirty;
    }

    void clear_output_topology_dirty() {
      topology_dirty = false;
    }

  private:
    std::vector<std::uint32_t> output_ids;
    bool topology_dirty {false};
  };
}  // namespace wl

/**
 * The classes defined in this macro block should only be used by
 * cpp files whose compilation depends on POLARIS_BUILD_WAYLAND
 */
#ifdef POLARIS_BUILD_WAYLAND

namespace wl {
  struct dmabuf_feedback_format_modifier_t {
    std::uint32_t format {};
    std::uint64_t modifier {};
  };

  struct dmabuf_feedback_tranche_t {
    bool target_device_valid {false};
    dev_t target_device {};
    std::uint32_t flags {0};
    std::vector<dmabuf_feedback_format_modifier_t> format_modifiers;
  };

  struct dmabuf_feedback_t {
    bool available {false};
    bool main_device_valid {false};
    dev_t main_device {};
    std::string main_device_path;
    std::vector<dmabuf_feedback_tranche_t> tranches;
  };

  using display_internal_t = util::safe_ptr<wl_display, wl_display_disconnect>;

  class frame_t {
  public:
    frame_t();
    ~frame_t() = default;
    void destroy();
    void reset_capture_descriptor();
    void reset_buffer();

    egl::surface_descriptor_t sd;
    ::gbm_bo *bo {nullptr};
    ::wl_buffer *buffer {nullptr};
    std::uint64_t buffer_key {0};
    std::uint32_t buffer_width {0};
    std::uint32_t buffer_height {0};
    std::uint32_t buffer_format {0};
    std::uint64_t buffer_modifier {0};
  };

  class dmabuf_t {
  public:
    enum status_e {
      WAITING,  ///< Waiting for a frame
      READY,  ///< Frame is ready
      REINIT,  ///< Reinitialize the frame
    };

    dmabuf_t();
    ~dmabuf_t();

    dmabuf_t(dmabuf_t &&) = delete;
    dmabuf_t(const dmabuf_t &) = delete;
    dmabuf_t &operator=(const dmabuf_t &) = delete;
    dmabuf_t &operator=(dmabuf_t &&) = delete;

    void listen(zwlr_screencopy_manager_v1 *screencopy_manager, zwp_linux_dmabuf_v1 *dmabuf_interface, wl_output *output, bool blend_cursor = false, wl_shm *shm = nullptr);
    void cancel();
    void set_feedback(const dmabuf_feedback_t *feedback) {
      this->feedback = feedback;
    }
    static void buffer_params_created(void *data, struct zwp_linux_buffer_params_v1 *params, struct wl_buffer *wl_buffer);
    static void buffer_params_failed(void *data, struct zwp_linux_buffer_params_v1 *params);
    void buffer(zwlr_screencopy_frame_v1 *frame, std::uint32_t format, std::uint32_t width, std::uint32_t height, std::uint32_t stride);
    void linux_dmabuf(zwlr_screencopy_frame_v1 *frame, std::uint32_t format, std::uint32_t width, std::uint32_t height);
    void buffer_done(zwlr_screencopy_frame_v1 *frame);
    void flags(zwlr_screencopy_frame_v1 *frame, std::uint32_t flags);
    void damage(zwlr_screencopy_frame_v1 *frame, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height);
    void ready(zwlr_screencopy_frame_v1 *frame, std::uint32_t tv_sec_hi, std::uint32_t tv_sec_lo, std::uint32_t tv_nsec);
    void failed(zwlr_screencopy_frame_v1 *frame);

    const extcopy_timing_sample_t &last_timing_sample() const {
      return timing_tracker.last_sample();
    }

    frame_t *get_next_frame() {
      return current_frame == &frames[0] ? &frames[1] : &frames[0];
    }

    status_e status;
    std::array<frame_t, 2> frames;
    frame_t *current_frame;
    zwlr_screencopy_frame_v1_listener listener;

    struct {
      bool supported {false};
      std::uint32_t format;
      std::uint32_t width;
      std::uint32_t height;
      std::uint32_t stride;
    } shm_info;

  private:
    struct pending_buffer_create_t {
      dmabuf_t *self {};
      frame_t *target {};
      zwlr_screencopy_frame_v1 *frame {};
      zwp_linux_buffer_params_v1 *params {};
      int wl_buffer_fd {-1};
    };

    bool init_gbm();
    void cleanup_gbm();
    void create_and_copy_dmabuf(zwlr_screencopy_frame_v1 *frame);
    void destroy_capture_frame(zwlr_screencopy_frame_v1 *frame);

    zwp_linux_dmabuf_v1 *dmabuf_interface {nullptr};
    wl_shm *shm_global {nullptr};
    const dmabuf_feedback_t *feedback {nullptr};
    zwlr_screencopy_frame_v1 *pending_frame {nullptr};
    pending_buffer_create_t *pending_buffer_create {nullptr};

    struct {
      bool supported {false};
      std::uint32_t format;
      std::uint32_t width;
      std::uint32_t height;
    } dmabuf_info;

  public:
    // SHM capture state (accessed by wlgrab)
    void *shm_data {nullptr};
    bool shm_frame_ready {false};  ///< Set by ready(), cleared after copy
    bool prefer_shm {false};
    bool prefer_linear_dmabuf {false};

  private:
    // GBM borrows this descriptor; buffers and the device die before it closes.
    file_t gbm_fd;
    ::gbm_device *gbm_device {nullptr};
    bool y_invert {false};

    int shm_fd {-1};
    std::size_t shm_size {0};
    ::wl_shm_pool *shm_pool {nullptr};
    ::wl_buffer *shm_buffer {nullptr};
    struct {
      bool valid {false};
      std::uint32_t format {0};
      std::uint32_t width {0};
      std::uint32_t height {0};
      std::uint32_t stride {0};
    } shm_buffer_info;
    bool logged_preferred_shm_capture {false};
    bool logged_shm_fallback_capture {false};
    bool logged_linear_dmabuf_attempt {false};
    bool logged_linear_dmabuf_unsupported {false};
    std::uint64_t next_buffer_key {1};
    bool invalid_presentation_timestamp_logged {false};
    extcopy_timing_tracker_t timing_tracker;

    void create_and_copy_shm(zwlr_screencopy_frame_v1 *frame);
    void cleanup_shm();
  };

  class display_t;

  class extcopy_t {
  public:
    enum status_e {
      WAITING,  ///< Waiting for constraints or a frame
      READY,  ///< Frame is ready
      REINIT,  ///< Reinitialize the frame/session
    };

    extcopy_t();
    ~extcopy_t();

    extcopy_t(extcopy_t &&) = delete;
    extcopy_t(const extcopy_t &) = delete;
    extcopy_t &operator=(const extcopy_t &) = delete;
    extcopy_t &operator=(extcopy_t &&) = delete;

    int init(
      display_t &display,
      ext_image_copy_capture_manager_v1 *copy_capture_manager,
      ext_output_image_capture_source_manager_v1 *output_capture_source_manager,
      zwp_linux_dmabuf_v1 *dmabuf_interface,
      wl_output *output,
      bool blend_cursor = false
    );
    void capture(display_t &display);
    static void buffer_params_created(void *data, struct zwp_linux_buffer_params_v1 *params, struct wl_buffer *wl_buffer);
    static void buffer_params_failed(void *data, struct zwp_linux_buffer_params_v1 *params);

    frame_t *get_next_frame() {
      return current_frame == &frames[0] ? &frames[1] : &frames[0];
    }

    std::string capture_render_node() const {
      return render_node;
    }

    std::optional<std::uint64_t> capture_modifier() const {
      if (status != READY || !current_frame || !current_frame->bo || !current_frame->buffer) {
        return std::nullopt;
      }

      return current_frame->sd.modifier;
    }

    const extcopy_timing_sample_t &last_timing_sample() const {
      return timing_tracker.last_sample();
    }

    status_e status;
    std::array<frame_t, 2> frames;
    frame_t *current_frame;

  private:
    struct format_constraints_t {
      std::uint32_t format {};
      bool implicit_modifier {false};
      std::vector<std::uint64_t> modifiers;
    };

    bool init_gbm_for_device(dev_t device);
    void cleanup_gbm();
    void destroy_capture_frame();
    void destroy_session();
    bool wait_for_status(display_t &display, std::chrono::milliseconds timeout);
    bool ensure_session(display_t &display);
    bool choose_format();
    bool populate_capture_descriptor(frame_t &target);
    bool allocate_buffer(display_t &display, frame_t &target);
    void reset_constraints();

    void session_buffer_size(ext_image_copy_capture_session_v1 *session, std::uint32_t width, std::uint32_t height);
    void session_shm_format(ext_image_copy_capture_session_v1 *session, std::uint32_t format);
    void session_dmabuf_format(ext_image_copy_capture_session_v1 *session, std::uint32_t format, wl_array *modifiers);
    void session_dmabuf_device(ext_image_copy_capture_session_v1 *session, wl_array *device);
    void session_done(ext_image_copy_capture_session_v1 *session);
    void session_stopped(ext_image_copy_capture_session_v1 *session);
    void frame_transform(ext_image_copy_capture_frame_v1 *frame, std::uint32_t transform);
    void frame_damage(ext_image_copy_capture_frame_v1 *frame, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height);
    void frame_presentation_time(ext_image_copy_capture_frame_v1 *frame, std::uint32_t tv_sec_hi, std::uint32_t tv_sec_lo, std::uint32_t tv_nsec);
    void frame_ready(ext_image_copy_capture_frame_v1 *frame);
    void frame_failed(ext_image_copy_capture_frame_v1 *frame, std::uint32_t reason);

    ext_image_copy_capture_session_v1_listener session_listener;
    ext_image_copy_capture_frame_v1_listener frame_listener;
    ext_image_copy_capture_manager_v1 *copy_capture_manager {nullptr};
    ext_output_image_capture_source_manager_v1 *output_capture_source_manager {nullptr};
    zwp_linux_dmabuf_v1 *dmabuf_interface {nullptr};
    wl_output *output {nullptr};
    ext_image_capture_source_v1 *capture_source {nullptr};
    ext_image_copy_capture_session_v1 *capture_session {nullptr};
    ext_image_copy_capture_frame_v1 *capture_frame_object {nullptr};
    // GBM borrows this descriptor; buffers and the device die before it closes.
    file_t gbm_fd;
    ::gbm_device *gbm_device {nullptr};
    std::string render_node;
    dev_t gbm_device_id {};
    bool gbm_device_id_valid {false};
    bool blend_cursor {false};
    bool session_paints_cursor {false};  ///< The cursor option the live capture_session was created with
    bool constraints_ready {false};
    bool buffer_size_valid {false};
    bool device_valid {false};
    bool chosen_format_valid {false};
    bool buffer_create_done {false};
    bool buffer_create_success {false};
    bool probe_failed_unknown_ {false};  ///< frame_failed(reason=0) fired during init probe
    bool invalid_presentation_timestamp_logged {false};
    std::uint32_t frame_width {0};
    std::uint32_t frame_height {0};
    dev_t device_id {};
    format_constraints_t chosen_format;
    std::vector<format_constraints_t> dmabuf_formats;
    std::uint64_t next_buffer_key {1};
    extcopy_timing_tracker_t timing_tracker;
  };

  /**
   * @brief Name an ext-image-copy status for a log line.
   */
  constexpr std::string_view extcopy_status_name(extcopy_t::status_e status) {
    switch (status) {
      case extcopy_t::WAITING:
        return "WAITING";
      case extcopy_t::READY:
        return "READY";
      case extcopy_t::REINIT:
        return "REINIT";
    }
    return "UNKNOWN";
  }

  class monitor_t {
  public:
    explicit monitor_t(wl_output *output, std::uint32_t registry_id = 0);

    monitor_t(monitor_t &&) = delete;
    monitor_t(const monitor_t &) = delete;
    monitor_t &operator=(const monitor_t &) = delete;
    monitor_t &operator=(monitor_t &&) = delete;

    void listen(zxdg_output_manager_v1 *output_manager);
    void xdg_name(zxdg_output_v1 *, const char *name);
    void xdg_description(zxdg_output_v1 *, const char *description);
    void xdg_position(zxdg_output_v1 *, std::int32_t x, std::int32_t y);
    void xdg_size(zxdg_output_v1 *, std::int32_t width, std::int32_t height);

    void xdg_done(zxdg_output_v1 *) {}

    void wl_geometry(wl_output *wl_output, std::int32_t x, std::int32_t y, std::int32_t physical_width, std::int32_t physical_height, std::int32_t subpixel, const char *make, const char *model, std::int32_t transform);

    void wl_mode(wl_output *wl_output, std::uint32_t flags, std::int32_t width, std::int32_t height, std::int32_t refresh);

    void wl_done(wl_output *wl_output) {}

    void wl_scale(wl_output *wl_output, std::int32_t factor);

    /**
     * @brief This output's rectangle on the desktop, in the desktop's units. An output turned a
     *        quarter or scaled covers a different rectangle there than viewport's mode size.
     */
    output_layout::rect_t logical_rect() const {
      return output_layout::logical_rect(layout);
    }

    wl_output *output;
    std::uint32_t registry_id;
    std::string name;
    std::string description;
    /// What a capture of this output sees: the offset is its xdg-output position, and the size is
    /// the current mode in output pixels, which is what the capture hands back.
    platf::touch_port_t viewport;
    /// What the compositor said about this output's place on the desktop.
    output_layout::output_t layout;
    std::int32_t current_refresh_millihz {};  ///< From the current wl_output mode, zero when unknown.
    wl_output_listener wl_listener;
    zxdg_output_v1_listener xdg_listener;
  };

  class interface_t {
    struct bind_t {
      std::uint32_t id;
      std::uint32_t version;
    };

  public:
    enum interface_e {
      XDG_OUTPUT,  ///< xdg-output
      WLR_EXPORT_DMABUF,  ///< screencopy manager
      LINUX_DMABUF,  ///< linux-dmabuf protocol
      EXT_OUTPUT_CAPTURE_SOURCE,  ///< ext output image capture source manager
      EXT_IMAGE_COPY_CAPTURE,  ///< ext image copy capture manager
      MAX_INTERFACES,  ///< Maximum number of interfaces
    };

    interface_t() noexcept;
    ~interface_t();

    interface_t(interface_t &&) = delete;
    interface_t(const interface_t &) = delete;
    interface_t &operator=(const interface_t &) = delete;
    interface_t &operator=(interface_t &&) = delete;

    void listen(wl_registry *registry);

    bool operator[](interface_e bit) const {
      return interface[bit];
    }

    bool output_topology_dirty() const {
      return output_registry_state.output_topology_dirty();
    }

    bool consume_output_topology_dirty() {
      if (!output_registry_state.output_topology_dirty()) {
        return false;
      }

      output_registry_state.clear_output_topology_dirty();
      return true;
    }

#ifdef POLARIS_TESTS
    void add_monitor_for_tests(std::uint32_t id);
    void remove_global_for_tests(std::uint32_t id);
#endif

    std::vector<std::unique_ptr<monitor_t>> monitors;
    zwlr_screencopy_manager_v1 *screencopy_manager {nullptr};
    zwp_linux_dmabuf_v1 *dmabuf_interface {nullptr};
    ext_output_image_capture_source_manager_v1 *output_capture_source_manager {nullptr};
    ext_image_copy_capture_manager_v1 *copy_capture_manager {nullptr};
    dmabuf_feedback_t dmabuf_feedback;
    zxdg_output_manager_v1 *output_manager {nullptr};
    wl_shm *shm {nullptr};

  private:
    void begin_feedback_update();
    void feedback_done(zwp_linux_dmabuf_feedback_v1 *feedback);
    void feedback_format_table(zwp_linux_dmabuf_feedback_v1 *feedback, int32_t fd, std::uint32_t size);
    void feedback_main_device(zwp_linux_dmabuf_feedback_v1 *feedback, wl_array *device);
    void feedback_tranche_done(zwp_linux_dmabuf_feedback_v1 *feedback);
    void feedback_tranche_target_device(zwp_linux_dmabuf_feedback_v1 *feedback, wl_array *device);
    void feedback_tranche_formats(zwp_linux_dmabuf_feedback_v1 *feedback, wl_array *indices);
    void feedback_tranche_flags(zwp_linux_dmabuf_feedback_v1 *feedback, std::uint32_t flags);
    void add_interface(wl_registry *registry, std::uint32_t id, const char *interface, std::uint32_t version);
    void del_interface(wl_registry *registry, uint32_t id);

    output_registry_state_t output_registry_state;
    std::bitset<MAX_INTERFACES> interface;
    wl_registry_listener listener;
    zwp_linux_dmabuf_feedback_v1 *dmabuf_feedback_object {nullptr};
    zwp_linux_dmabuf_feedback_v1_listener dmabuf_feedback_listener;
    dmabuf_feedback_t pending_dmabuf_feedback;
    dmabuf_feedback_tranche_t pending_dmabuf_feedback_tranche;
    std::vector<dmabuf_feedback_format_modifier_t> dmabuf_feedback_table;
    bool dmabuf_feedback_update_in_progress {false};
    bool dmabuf_feedback_tranche_active {false};
  };

  class display_t {
  public:
    /**
     * @brief Initialize display.
     * If display_name == nullptr -> display_name = std::getenv("WAYLAND_DISPLAY")
     * @param display_name The name of the display.
     * @return 0 on success, -1 on failure.
     */
    int init(const char *display_name = nullptr);

    // Roundtrip with Wayland connection
    void roundtrip();

    // Wait up to the timeout to read and dispatch new events
    bool dispatch(std::chrono::milliseconds timeout);

    // Get the registry associated with the display
    // No need to manually free the registry
    wl_registry *registry();

    inline display_internal_t::pointer get() {
      return display_internal.get();
    }

  private:
    display_internal_t display_internal;
  };

  std::vector<std::unique_ptr<monitor_t>> monitors(const char *display_name = nullptr);

  /**
   * @brief The desktop the outputs make together: the smallest rectangle holding each output's
   *        rectangle, in desktop pixels.
   */
  output_layout::desktop_t measure_desktop(const std::vector<std::unique_ptr<monitor_t>> &monitors);

  /**
   * @brief One output's capture, in the two units a capture and input each count in.
   */
  struct capture_geometry_t {
    /// What a capture of the output hands back: output pixels, before the transform and the scale.
    int frame_width = 0;
    int frame_height = 0;
    /// Where absolute input places the output and what it spans: in desktop pixels, counted from
    /// the desktop's corner, or for an output turned a quarter, as 1.4.13 placed it.
    output_layout::input_placement_t input;

    /**
     * @brief Give a display this geometry: the frame to capture and encode, and the rest to input.
     */
    void apply_to(platf::display_t &display) const {
      display.width = frame_width;
      display.height = frame_height;
      display.offset_x = input.screen.x;
      display.offset_y = input.screen.y;
      display.input_width = input.screen.width;
      display.input_height = input.screen.height;
      display.input_counts_from_screen = input.counts_from_screen;
      display.env_width = input.extents.width;
      display.env_height = input.extents.height;
    }
  };

  /**
   * @brief Where a capture of monitors[index] sits.
   */
  capture_geometry_t capture_geometry(const std::vector<std::unique_ptr<monitor_t>> &monitors, std::size_t index);

  /**
   * @brief While alive on this thread, output enumeration logs at debug instead of info.
   * @details The console's stats poll enumerates outputs on a timer; the nine info lines that
   *          describe a capture start are noise when they repeat every refresh, and they drowned
   *          the evidence in a support bundle. Capture initialisation stays at info.
   */
  class quiet_enumeration_scope_t {
  public:
    quiet_enumeration_scope_t();
    ~quiet_enumeration_scope_t();
    quiet_enumeration_scope_t(const quiet_enumeration_scope_t &) = delete;
    quiet_enumeration_scope_t &operator=(const quiet_enumeration_scope_t &) = delete;
  };
  bool enumeration_is_quiet();

  /**
   * @brief The render node the host compositor last reported as its DMA-BUF main device.
   * @details Recorded by monitors() when it enumerates the host desktop (not a private
   *          compositor socket). Empty until an enumeration has run. This is how the Doctor
   *          knows which GPU the desktop renders on before any stream has started.
   */
  std::string last_compositor_main_device();
#ifdef POLARIS_TESTS
  std::string render_node_from_drm_device_for_tests(dev_t device);
#endif
  int init();
}  // namespace wl
#else

struct wl_output;
struct zxdg_output_manager_v1;

namespace wl {
  class monitor_t {
  public:
    monitor_t(wl_output *output, std::uint32_t registry_id = 0);

    monitor_t(monitor_t &&) = delete;
    monitor_t(const monitor_t &) = delete;
    monitor_t &operator=(const monitor_t &) = delete;
    monitor_t &operator=(monitor_t &&) = delete;

    void listen(zxdg_output_manager_v1 *output_manager);

    output_layout::rect_t logical_rect() const {
      return output_layout::logical_rect(layout);
    }

    wl_output *output;
    std::uint32_t registry_id;
    std::string name;
    std::string description;
    platf::touch_port_t viewport;
    output_layout::output_t layout;
    std::int32_t current_refresh_millihz {};  ///< From the current wl_output mode, zero when unknown.
  };

  inline std::vector<std::unique_ptr<monitor_t>> monitors(const char *display_name = nullptr) {
    return {};
  }

  class quiet_enumeration_scope_t {};

  inline bool enumeration_is_quiet() {
    return false;
  }

  inline std::string last_compositor_main_device() {
    return {};
  }

  inline int init() {
    return -1;
  }
}  // namespace wl
#endif
