/**
 * @file src/config.h
 * @brief Declarations for the configuration of Sunshine.
 */
#pragma once
#include "vaapi_config.h"

// standard includes
#include <bitset>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// local includes
#include "nvenc/nvenc_config.h"

namespace config {
  inline constexpr bool default_mouse_cursor_visible = true;

  // track modified config options
  inline std::unordered_map<std::string, std::string> modified_config_settings;

  struct video_t {
    bool limit_framerate;
    bool double_refreshrate;
    // ffmpeg params
    int qp;  // higher == more compression and less quality

    int hevc_mode;
    int av1_mode;
    int hdr_mode;  // 0 = off, 1 = auto, 2 = always enabled
    int nvenc_tune;  // NVENC tuning: 1 = high quality, 2 = low latency, 3 = ultra low latency

    int min_threads;  // Minimum number of threads/slices for CPU encoding

    struct {
      std::string sw_preset;
      std::string sw_tune;
      std::optional<int> svtav1_preset;
    } sw;

    nvenc::nvenc_config nv;
    bool nv_realtime_hags;
    bool nv_opengl_vulkan_on_dxgi;
    bool nv_sunshine_high_power_mode;

    struct {
      int preset;
      int multipass;
      int h264_coder;
      int aq;
      int vbv_percentage_increase;
    } nv_legacy;

    struct {
      std::optional<int> qsv_preset;
      std::optional<int> qsv_cavlc;
      bool qsv_slow_hevc;
    } qsv;

    struct {
      std::optional<int> amd_usage_h264;
      std::optional<int> amd_usage_hevc;
      std::optional<int> amd_usage_av1;
      std::optional<int> amd_rc_h264;
      std::optional<int> amd_rc_hevc;
      std::optional<int> amd_rc_av1;
      std::optional<int> amd_enforce_hrd;
      std::optional<int> amd_quality_h264;
      std::optional<int> amd_quality_hevc;
      std::optional<int> amd_quality_av1;
      std::optional<int> amd_preanalysis;
      std::optional<int> amd_vbaq;
      int amd_coder;
    } amd;

    struct {
      int vt_allow_sw;
      int vt_require_sw;
      int vt_realtime;
      int vt_coder;
    } vt;

    vaapi::settings_t vaapi;

    struct {
      int tune;
      int rc_mode;
      int quality;  ///< FFmpeg Vulkan Video encode quality level: 0 = driver default
    } vk;

    std::string capture;
    std::string encoder;
    std::string adapter_name;
    std::string output_name;

    struct dd_t {
      struct workarounds_t {
        std::chrono::milliseconds hdr_toggle_delay;  ///< Specify whether to apply HDR high-contrast color workaround and what delay to use.
      };

      enum class config_option_e {
        disabled,  ///< Disable the configuration for the device.
        verify_only,  ///< @seealso{display_device::SingleDisplayConfiguration::DevicePreparation}
        ensure_active,  ///< @seealso{display_device::SingleDisplayConfiguration::DevicePreparation}
        ensure_primary,  ///< @seealso{display_device::SingleDisplayConfiguration::DevicePreparation}
        ensure_only_display  ///< @seealso{display_device::SingleDisplayConfiguration::DevicePreparation}
      };

      enum class resolution_option_e {
        disabled,  ///< Do not change resolution.
        automatic,  ///< Change resolution and use the one received from Moonlight.
        manual  ///< Change resolution and use the manually provided one.
      };

      enum class refresh_rate_option_e {
        disabled,  ///< Do not change refresh rate.
        automatic,  ///< Change refresh rate and use the one received from Moonlight.
        manual  ///< Change refresh rate and use the manually provided one.
      };

      enum class hdr_option_e {
        disabled,  ///< Do not change HDR settings.
        automatic  ///< Change HDR settings and use the state requested by Moonlight.
      };

      struct mode_remapping_entry_t {
        std::string requested_resolution;
        std::string requested_fps;
        std::string final_resolution;
        std::string final_refresh_rate;
      };

      struct mode_remapping_t {
        std::vector<mode_remapping_entry_t> mixed;  ///< To be used when `resolution_option` and `refresh_rate_option` is set to `automatic`.
        std::vector<mode_remapping_entry_t> resolution_only;  ///< To be use when only `resolution_option` is set to `automatic`.
        std::vector<mode_remapping_entry_t> refresh_rate_only;  ///< To be use when only `refresh_rate_option` is set to `automatic`.
      };

      config_option_e configuration_option;
      resolution_option_e resolution_option;
      std::string manual_resolution;  ///< Manual resolution in case `resolution_option == resolution_option_e::manual`.
      refresh_rate_option_e refresh_rate_option;
      std::string manual_refresh_rate;  ///< Manual refresh rate in case `refresh_rate_option == refresh_rate_option_e::manual`.
      hdr_option_e hdr_option;
      std::chrono::milliseconds config_revert_delay;  ///< Time to wait until settings are reverted (after stream ends/app exists).
      bool config_revert_on_disconnect;  ///< Specify whether to revert display configuration on client disconnect.
      mode_remapping_t mode_remapping;
      workarounds_t wa;
    } dd;

    struct adaptive_bitrate_t {
      bool enabled;
      int min_bitrate_kbps;
      int max_bitrate_kbps;  ///< adaptive_bitrate_max: read so old files load, and warned about; never cuts a client's bitrate.
      bool native_downward = false;  ///< Separate experimental host opt-in; Live Tuning On does not enable it.
    } adaptive_bitrate;

    int max_bitrate;  // Maximum bitrate, sets ceiling in kbps for bitrate requested from client
    double minimum_fps_target;  ///< Lowest framerate that will be used when streaming. Range 0-1000, 0 = half of client's requested framerate.

    int color_range;  ///< Color range override: 0 = client decides, 1 = force limited/MPEG, 2 = force full/JPEG

    struct linux_display_t {
      std::string streaming_output;   ///< Output name to enable for streaming (e.g. "HDMI-A-1")
      std::string primary_output;     ///< Main display to restore as primary after streaming (e.g. "DP-3")
      bool auto_manage_displays;      ///< Enable/disable automatic display management via kscreen-doctor
      bool use_cage_compositor;       ///< Launch games inside cage nested compositor for clean KMS capture
      bool headless_mode;            ///< Run labwc with headless backend (no visible window on desktop)
      bool prefer_gpu_native_capture;  ///< Prefer a GPU-native DMA-BUF path even if that requires windowed labwc
      bool capture_profile;          ///< Emit periodic transport-tagged capture timing summaries
      /**
       * @brief Refresh ceiling, in Hz, for launches where Polaris creates the
       * display itself (Private Stream, Host Virtual Display, Desktop Takeover,
       * Gamescope). 0 means the built-in default. Key: headless_max_refresh_rate.
       */
      int headless_max_refresh_rate;
      /**
       * @brief First-class stream mode id (headless_stream, windowed_stream, …).
       * Empty means derive from legacy booleans on load.
       */
      std::string stream_mode;
      /**
       * @brief Private nested compositor backend for Private Stream modes.
       * "labwc" (default) or "gamescope" (reserved; not available yet).
       */
      std::string private_runtime;
      /**
       * @brief When auto-managing a dongle/EVDI streaming output: "privacy" makes it
       * primary and disables primary_output; "off" keeps physical primary (extended).
       */
      std::string headless_swap_mode;
      /**
       * @brief linux_streaming_output as loaded at startup, or as last written
       * by a client mode switch.
       *
       * Loading a mode that owns no connector retires streaming_output, so a
       * stale connector cannot pin capture or fullscreen hints. The
       * kscreen-doctor Host Virtual Display fallback still has to be offered
       * with the saved connector, so it reads this copy. Not a configuration
       * key, and not updated by a web save until Polaris restarts.
       */
      std::string saved_streaming_output;
      /**
       * @brief Which backend Host Virtual Display uses: auto, evdi, kwin, wlr or kscreen.
       * Kept last: the defaults in config.cpp are positional.
       */
      std::string virtual_display_backend;
    } linux_display;

    std::string fallback_mode;
    std::string display_plan;
    bool isolated_virtual_display_option;
    bool ignore_encoder_probe_failure;
    bool browser_streaming;

    struct ai_optimizer_t {
      bool enabled = false;
      std::string provider;
      std::string model;
      std::string auth_mode;
      std::string api_key;
      std::string base_url;
      bool use_subscription = false;  // Legacy fallback for older configs/UI subscription modes.
      std::string codex_home;
      int timeout_ms = 5000;
      int cache_ttl_hours = 168;
    } ai_optimizer;

    // Private qualification opt-in; authenticated sessions snapshot it at admission.
    bool vrr_source_pacing = false;
  };

  struct audio_t {
    std::string sink;
    std::string virtual_sink;
    bool stream;
    bool install_steam_drivers;
    bool keep_default;
    bool auto_capture;
  };

  constexpr int ENCRYPTION_MODE_NEVER = 0;  // Never use video encryption, even if the client supports it
  constexpr int ENCRYPTION_MODE_OPPORTUNISTIC = 1;  // Use video encryption if available, but stream without it if not supported
  constexpr int ENCRYPTION_MODE_MANDATORY = 2;  // Always use video encryption and refuse clients that can't encrypt

  struct stream_t {
    std::chrono::milliseconds ping_timeout;
    std::chrono::seconds disconnect_resume_timeout;

    std::string file_apps;

    int fec_percentage;

    // Video encryption settings for LAN and WAN streams
    int lan_encryption_mode;
    int wan_encryption_mode;

    // Maximum number of simultaneous streaming sessions (0 = unlimited)
    int max_sessions;

    // Experimental, off by default and config-file only: pace each session's video at its own negotiated
    // total times wire_pacing_headroom percent, instead of at about 80% of 1 Gbps. See stream_pacing.h.
    bool wire_pacing;
    int wire_pacing_headroom;
  };

  struct nvhttp_t {
    // Could be any of the following values:
    // pc|lan|wan
    std::string origin_web_ui_allowed;

    std::string pkey;
    std::string cert;

    std::string sunshine_name;

    std::string file_state;

    std::string external_ip;

    std::vector<std::string> trusted_subnets;
    bool trusted_subnet_auto_pairing;
  };

  struct input_t {
    std::unordered_map<int, int> keybindings;

    std::chrono::milliseconds back_button_timeout;
    std::chrono::milliseconds key_repeat_delay;
    std::chrono::duration<double> key_repeat_period;

    std::string gamepad;
    bool ds4_back_as_touchpad_click;
    bool motion_as_ds4;
    bool touchpad_as_ds4;
    bool ds5_inputtino_randomize_mac;
    bool headless_gamepad_isolation;
    bool client_gamepad_seat_isolation;
    bool client_keyboard_mouse_seat_isolation;
    bool multiseat_moonlight_input;

    bool keyboard;
    bool mouse;
    bool mouse_cursor_visible;
    bool controller;

    bool always_send_scancodes;

    bool high_resolution_scrolling;
    bool native_pen_touch;

    bool enable_input_only_mode;
    bool forward_rumble;
  };

  namespace flag {
    enum flag_e : std::size_t {
      PIN_STDIN = 0,  ///< Read PIN from stdin instead of http
      FRESH_STATE,  ///< Do not load or save state
      FORCE_VIDEO_HEADER_REPLACE,  ///< force replacing headers inside video data
      UPNP,  ///< Try Universal Plug 'n Play
      CONST_PIN,  ///< Use "universal" pin
      FLAG_SIZE  ///< Number of flags
    };
  }  // namespace flag

  struct prep_cmd_t {
    prep_cmd_t(std::string &&do_cmd, std::string &&undo_cmd, bool &&elevated):
        do_cmd(std::move(do_cmd)),
        undo_cmd(std::move(undo_cmd)),
        elevated(std::move(elevated)) {
    }

    explicit prep_cmd_t(std::string &&do_cmd, bool &&elevated):
        do_cmd(std::move(do_cmd)),
        elevated(std::move(elevated)) {
    }

    std::string do_cmd;
    std::string undo_cmd;
    bool managed_steam_cleanup = false;
    bool elevated;
  };

  struct server_cmd_t {
    server_cmd_t(std::string &&cmd_name, std::string &&cmd_val, bool &&elevated):
        cmd_name(std::move(cmd_name)),
        cmd_val(std::move(cmd_val)),
        elevated(std::move(elevated)) {
    }
    std::string cmd_name;
    std::string cmd_val;
    bool elevated;
  };

  struct sunshine_t {
    bool hide_tray_controls;
    bool enable_pairing;
    bool enable_discovery;
    bool envvar_compatibility_mode;
    std::string locale;
    int min_log_level;
    std::bitset<flag::FLAG_SIZE> flags;
    std::string credentials_file;

    std::string username;
    std::string password;
    std::string salt;
    std::string password_hash_scheme;
    std::string api_key;
    std::string steamgriddb_api_key;  // SteamGridDB API key for non-Steam cover art

    std::string config_file;

    struct cmd_t {
      std::string name;
      int argc;
      char **argv;
    } cmd;

    std::uint16_t port;
    std::string address_family;

    std::string log_file;
    bool notify_pre_releases;
    bool legacy_ordering;
    bool system_tray;
    bool beat_times_lookup;  // resolve unknown titles against How Long To Beat
    std::vector<prep_cmd_t> prep_cmds;
    std::vector<prep_cmd_t> state_cmds;
    std::vector<server_cmd_t> server_cmds;

    // Gate-authoritative benchmark run capture's control plane
    // (measurement-spec-v1.md 6.4). Disabled by default per spec - a
    // process restart is required to enable it, matching "must require an
    // explicit benchmark-mode enable at process start" rather than a
    // dynamically-toggleable runtime setting.
    bool benchmark_mode_enabled;

    // Host sleep is opt in. A paired client asking the host to suspend takes
    // the machine away from everyone on it with no undo from the couch, so it
    // stays off until the host owner turns it on.
    bool host_sleep_enabled;
    bool keep_desktop_steam_running;
  };

  struct recording_t {
    bool enabled = false;                ///< Master enable for recording features
    bool replay_buffer = false;          ///< If true, use replay buffer mode instead of continuous
    std::string output_dir;              ///< Where to save recordings (empty = appdata/recordings)
    int replay_buffer_minutes = 5;       ///< How many minutes to keep in replay buffer
  };

  struct multiseat_t {
    bool enabled = false;
    std::string config_file;
  };
  extern multiseat_t multiseat;
  extern video_t video;
  extern audio_t audio;
  extern stream_t stream;
  extern nvhttp_t nvhttp;
  extern input_t input;
  extern sunshine_t sunshine;
  extern recording_t recording;

  bool is_sensitive_config_key(std::string_view name);
  std::string redact_config_value(std::string_view name, std::string_view value);

  namespace nv {
    nvenc::nvenc_split_encode_mode split_encode_mode_from_view(const std::string_view &mode);
  }

  /**
   * @brief The Home emulation holds the Home button for this long.
   *
   * A `back_button_timeout` shorter than this produces an emulated press longer
   * than the window that triggers it, which no one configures on purpose.
   */
  constexpr int back_button_emulated_press_ms = 100;

  /**
   * @brief Explain a `back_button_timeout` that makes Back/Select unusable.
   *
   * The value is milliseconds, so `2` means two milliseconds rather than two
   * seconds: Back/Select is released by the emulation almost the instant it goes
   * down, and every press turns into Home. It reads as a broken controller, not
   * as a configuration mistake, and it cost a full evtest trace to diagnose the
   * first time.
   *
   * @param timeout_ms Configured value in milliseconds.
   * @return The warning, or empty when the value is disabled or plausible.
   */
  std::string back_button_timeout_warning(int timeout_ms);

  /**
   * @brief Warn about a settings file that still sets adaptive_bitrate_max.
   *
   * The key is still read so older files load, but a stream lifts it to the
   * bitrate its client asked for, so it caps nothing. A host that set it as a
   * cap would otherwise lose that cap without a word; max_bitrate is the cap.
   *
   * @param vars Parsed settings, before adaptive_bitrate_max is consumed.
   * @return The warning, or empty when the file does not set the key.
   */
  std::string retired_adaptive_bitrate_max_warning(const std::unordered_map<std::string, std::string> &vars);

  /**
   * @brief Parse a boolean configuration value.
   *
   * Recognizes the documented spellings case-insensitively and in both
   * directions, so `Enabled` and `enabled` agree. Text that is not a boolean at
   * all, such as a mode name pasted onto a boolean key, returns nullopt rather
   * than quietly reading as false.
   *
   * @param value Raw configuration text.
   * @return The parsed value, or nullopt when the text is not a boolean.
   */
  std::optional<bool> parse_bool(std::string_view value);

  /// Strict private opt-in; malformed or absent values cannot activate it.
  bool source_pacing_setting(std::unordered_map<std::string, std::string> &vars);

  /**
   * @brief The capture setting in parsed configuration variables, the way startup parses it.
   *
   * Consumes the key, as apply_config consumes it, and returns current when the
   * key is absent. A literal auto comes back empty: every backend chooser reads
   * an empty value as auto, and the word itself reached the capture evaluation
   * as a backend name it did not know.
   */
  std::string capture_setting(std::unordered_map<std::string, std::string> &vars, std::string current);

#ifdef POLARIS_TESTS
  // The startup parsers for integer settings, so a test can check what they keep for a refused value.
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input);
  void int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::optional<int> &input);
  void int_between_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, int &input, const std::pair<int, int> &range);
  void map_int_int_f(std::unordered_map<std::string, std::string> &vars, const std::string &name, std::unordered_map<int, int> &input);
#endif

  int write_config_with_vaapi_settings(const std::string &path, const std::string &contents,
                                     const std::optional<std::string> &expected = std::nullopt);

  vaapi::settings_t parse_vaapi_settings(const std::unordered_map<std::string, std::string> &vars,
                                       vaapi::settings_t initial = {});

  extern bool created_default_library;
  int parse(int argc, char *argv[]);
  bool is_valid_command_prefix(std::string_view argument);
  std::unordered_map<std::string, std::string> parse_config(const std::string_view &file_content);

  /**
   * @brief The SteamGridDB API key the running host uses. Safe to call from any thread.
   */
  std::string steamgriddb_api_key();

  /**
   * @brief Replace the SteamGridDB API key the running host uses, after a configuration save.
   */
  void set_steamgriddb_api_key(std::string key);

  /**
   * @brief The trusted subnets pairing checks. Safe to call from any thread.
   */
  std::vector<std::string> trusted_subnets();

  /**
   * @brief Whether a client on a trusted subnet may pair without a PIN. Safe to call from any thread.
   */
  bool trusted_subnet_auto_pairing();

  /**
   * @brief Replace the trusted network settings the running host uses.
   */
  void set_trusted_network(std::vector<std::string> subnets, bool auto_pairing);

  /**
   * @brief Apply the trusted network settings in saved configuration variables to the running host.
   * @details Both keys are parsed the way startup parses them, from their defaults, so a key
   *          removed from the file turns its setting off.
   */
  void apply_trusted_network(std::unordered_map<std::string, std::string> vars);

  /**
   * @brief The AI explanation settings in parsed configuration variables, starting from the built-in defaults.
   * @param vars Parsed variables; the AI keys are consumed, as apply_config consumes them.
   */
  video_t::ai_optimizer_t ai_optimizer_settings(std::unordered_map<std::string, std::string> &vars);

  /**
   * @brief Restrict the configuration file, which can contain write-only secrets, to at most 0600.
   * @details Only a regular file this process owns is changed; stricter owner access is kept. A
   *          symlink, another user's file or a missing file is left as it is.
   * @param path The configuration file.
   * @return False when the file needed restricting and could not be, which is logged.
   */
  bool restrict_config_file_mode(const std::filesystem::path &path);

  /**
   * @brief The contents a new install's configuration file starts with.
   * @param private_stream_available Whether labwc and wlr-randr are on the PATH.
   * @return Private Stream as the stream mode when it can run, otherwise nothing, which leaves Mirror Desktop.
   */
  std::string new_install_config(bool private_stream_available);

  /**
   * @brief What startup did about Live Tuning's 1.5.0 default in an existing configuration file.
   */
  enum class live_tuning_default_migration_e {
    already_applied,  ///< An earlier start did this, so the file is left as it is.
    turned_on,  ///< The file kept Live Tuning off and now says enabled.
    left_as_is,  ///< The file did not keep Live Tuning off, so there was nothing to change.
    failed,  ///< The file or the record could not be read or written; the next start tries again.
  };

  /**
   * @brief Turn Live Tuning on, once, in a configuration file saved before 1.5.0.
   * @details Live Tuning was off by default before 1.5.0, and every settings save wrote the value it had
   *          into the file, so `adaptive_bitrate_enabled = disabled` there is usually the old default
   *          rather than a choice. The first start of 1.5.0 turns it on and notes that in @p record, so
   *          a host that turns it off afterwards keeps it off. An unreadable record changes nothing,
   *          since it cannot say whether this already ran.
   * @param config_file The configuration file.
   * @param record The state file beside it that lists the settings migrations already applied.
   */
  live_tuning_default_migration_e migrate_live_tuning_default(const std::string &config_file,
                                                              const std::filesystem::path &record);

  /**
   * @brief The configuration file's variables as this process read them at startup, before command
   *        line overrides, or nothing before the file was read. Safe to call from any thread.
   * @details A settings save compares the file it wrote against these, so an earlier change that still
   *          waits for a restart keeps saying so, and a change reverted to its loaded value needs none.
   */
  std::optional<std::unordered_map<std::string, std::string>> loaded_config_file_vars();
}  // namespace config
