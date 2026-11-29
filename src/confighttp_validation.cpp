/**
 * @file src/confighttp_validation.cpp
 * @brief Input validation helpers for Web UI write endpoints.
 */
#include "confighttp_validation.h"
#include "app_launch_as.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <string>

using namespace std::literals;

namespace confighttp::validation {
  namespace {
    template<typename T, std::size_t N>
    bool contains(const std::array<T, N> &values, const T &needle) {
      return std::find(values.begin(), values.end(), needle) != values.end();
    }

    bool has_line_break_or_nul(std::string_view value) {
      return value.find('\n') != std::string_view::npos
        || value.find('\r') != std::string_view::npos
        || value.find('\0') != std::string_view::npos;
    }

    bool is_safe_key(std::string_view key) {
      if (key.empty() || !std::isalnum(static_cast<unsigned char>(key.front()))) {
        return false;
      }

      return std::all_of(key.begin(), key.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.';
      });
    }

    bool is_env_key(std::string_view key) {
      if (key.empty()) {
        return false;
      }

      const auto first = static_cast<unsigned char>(key.front());
      if (!(std::isalpha(first) || first == '_')) {
        return false;
      }

      return std::all_of(key.begin() + 1, key.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '_';
      });
    }

    bool is_uuid(std::string_view value) {
      constexpr std::array<std::size_t, 4> hyphen_positions {8, 13, 18, 23};
      if (value.size() != 36) {
        return false;
      }

      for (std::size_t i = 0; i < value.size(); ++i) {
        if (contains(hyphen_positions, i)) {
          if (value[i] != '-') {
            return false;
          }
          continue;
        }

        if (!std::isxdigit(static_cast<unsigned char>(value[i]))) {
          return false;
        }
      }

      return true;
    }

    // Sorted and unique; the single source of truth for response-only keys.
    // confighttp's saveConfig and config.cpp's apply_config both consume this
    // through the public helpers below, and getConfig serves it to the web UI
    // as config_response_only_keys.
    constexpr std::array response_only_config_keys_list {
      "ai_auto_quality_enabled"sv,
      "ai_explanations_ready"sv,
      "client_settings_authority"sv,
      "client_settings_available"sv,
      "client_settings_effective_stream_display_mode"sv,
      "client_settings_effective_stream_display_mode_label"sv,
      "client_settings_endpoint"sv,
      "client_settings_endpoint_base_url"sv,
      "client_settings_endpoint_https_port"sv,
      "client_settings_endpoint_origin"sv,
      "client_settings_endpoint_path"sv,
      "client_settings_endpoint_same_origin"sv,
      "client_settings_endpoint_url"sv,
      "client_settings_live_fields"sv,
      "client_settings_relaunch_required"sv,
      "client_settings_restart_fields"sv,
      "client_settings_stream_display_mode"sv,
      "client_settings_stream_display_mode_label"sv,
      "client_settings_sync_mode"sv,
      "client_settings_v1"sv,
      "config_response_only_keys"sv,
      "configuration_revision"sv,
      "encoder_codec_support"sv,
      "has_ai_api_key"sv,
      "has_api_key"sv,
      "has_steamgriddb_api_key"sv,
      "host_default_stream_path_id"sv,
      "host_default_stream_path_label"sv,
      "live_tuning"sv,
      "platform"sv,
      "runtime_backend"sv,
      "runtime_effective_headless"sv,
      "runtime_gpu_native_override_active"sv,
      "runtime_requested_headless"sv,
      "status"sv,
      "stream_display_mode"sv,
      "stream_display_mode_options"sv,
      "stream_path_id"sv,
      "stream_path_label"sv,
      "vdisplayAvailable"sv,
      "vdisplayBackend"sv,
      "vdisplayStatus"sv,
      "version"sv,
    };

    static_assert(std::ranges::is_sorted(response_only_config_keys_list), "response-only key list must stay sorted");
    static_assert(std::ranges::adjacent_find(response_only_config_keys_list) == response_only_config_keys_list.end(), "response-only key list must stay unique");

    constexpr std::array allowed_config_keys {
      "adapter_name"sv,
      "adaptive_bitrate_enabled"sv,
      "adaptive_bitrate_max"sv,
      "adaptive_bitrate_min"sv,
      "address_family"sv,
      "ai_api_key"sv,
      "ai_auth_mode"sv,
      "ai_base_url"sv,
      "ai_cache_ttl_hours"sv,
      "ai_codex_home"sv,
      "ai_enabled"sv,
      "ai_model"sv,
      "ai_provider"sv,
      "ai_timeout_ms"sv,
      "ai_use_subscription"sv,
      "always_send_scancodes"sv,
      "amd_coder"sv,
      "amd_enforce_hrd"sv,
      "amd_preanalysis"sv,
      "amd_quality"sv,
      "amd_rc"sv,
      "amd_usage"sv,
      "amd_vbaq"sv,
      "api_key"sv,
      "audio_sink"sv,
      "auto_capture_sink"sv,
      "av1_mode"sv,
      "back_button_timeout"sv,
      "beat_times_lookup"sv,
      "keep_desktop_steam_running"sv,
      "host_sleep_enabled"sv,
      "benchmark_mode_enabled"sv,
      "browser_streaming"sv,
      "capture"sv,
      "cert"sv,
      "clear_ai_api_key"sv,
      "clear_steamgriddb_api_key"sv,
      "color_range"sv,
      "client_gamepad_seat_isolation"sv,
      "client_keyboard_mouse_seat_isolation"sv,
      "controller"sv,
      "credentials_file"sv,
      "dd_config_revert_delay"sv,
      "dd_config_revert_on_disconnect"sv,
      "dd_configuration_option"sv,
      "dd_hdr_option"sv,
      "dd_manual_refresh_rate"sv,
      "dd_manual_resolution"sv,
      "dd_mode_remapping"sv,
      "disconnect_resume_timeout_seconds"sv,
      "display_plan"sv,
      "dd_refresh_rate_option"sv,
      "dd_resolution_option"sv,
      "dd_wa_hdr_toggle_delay"sv,
      "double_refreshrate"sv,
      "ds4_back_as_touchpad_click"sv,
      "ds5_inputtino_randomize_mac"sv,
      "enable_discovery"sv,
      "enable_input_only_mode"sv,
      "enable_pairing"sv,
      "encoder"sv,
      "envvar_compatibility_mode"sv,
      "external_ip"sv,
      "fallback_mode"sv,
      "fec_percentage"sv,
      "file_apps"sv,
      "file_state"sv,
      "forward_rumble"sv,
      "gamepad"sv,
      "headless_gamepad_isolation"sv,
      "global_prep_cmd"sv,
      "global_state_cmd"sv,
      "hdr_mode"sv,
      "headless_max_refresh_rate"sv,
      "headless_mode"sv,
      "hevc_mode"sv,
      "hide_tray_controls"sv,
      "high_resolution_scrolling"sv,
      "ignore_encoder_probe_failure"sv,
      "install_steam_audio_drivers"sv,
      "isolated_virtual_display_option"sv,
      "keep_sink_default"sv,
      "key_repeat_delay"sv,
      "key_repeat_frequency"sv,
      "key_rightalt_to_key_win"sv,
      "keybindings"sv,
      "keyboard"sv,
      "lan_encryption_mode"sv,
      "legacy_ordering"sv,
      "limit_framerate"sv,
      "linux_auto_manage_displays"sv,
      "linux_capture_profile"sv,
      "linux_prefer_gpu_native_capture"sv,
      "linux_primary_output"sv,
      "headless_swap_mode"sv,
      "headless_swap_primary"sv,
      "linux_private_runtime"sv,
      "linux_stream_mode"sv,
      "linux_streaming_output"sv,
      "linux_use_cage_compositor"sv,
      "linux_virtual_display_backend"sv,
      "locale"sv,
      "log_path"sv,
      "max_bitrate"sv,
      "max_sessions"sv,
      "min_log_level"sv,
      "min_threads"sv,
      "minimum_fps_target"sv,
      "motion_as_ds4"sv,
      "mouse"sv,
      "mouse_cursor_visible"sv,
      "multiseat_moonlight_input"sv,
      "native_pen_touch"sv,
      "notify_pre_releases"sv,
      "nvenc_h264_cavlc"sv,
      "nvenc_intra_refresh"sv,
      "nvenc_latency_over_power"sv,
      "nvenc_opengl_vulkan_on_dxgi"sv,
      "nvenc_preset"sv,
      "nvenc_realtime_hags"sv,
      "nvenc_split_encode_mode"sv,
      "nvenc_spatial_aq"sv,
      "nvenc_tune"sv,
      "nvenc_twopass"sv,
      "nvenc_vbv_increase"sv,
      "origin_web_ui_allowed"sv,
      "output_name"sv,
      "ping_timeout"sv,
      "pkey"sv,
      "port"sv,
      "qp"sv,
      "qsv_coder"sv,
      "qsv_preset"sv,
      "qsv_slow_hevc"sv,
      "recording_enabled"sv,
      "recording_output_dir"sv,
      "recording_replay_buffer"sv,
      "recording_replay_buffer_minutes"sv,
      "server_cmd"sv,
      "steamgriddb_api_key"sv,
      "stream_audio"sv,
      "sunshine_name"sv,
      "sw_preset"sv,
      "sw_tune"sv,
      "system_tray"sv,
      "touchpad_as_ds4"sv,
      "trusted_subnet_auto_pairing"sv,
      "trusted_subnets"sv,
      "upnp"sv,
      "vaapi_blbrc"sv,
      "vaapi_quality"sv,
      "vaapi_rc"sv,
      "vaapi_strict_rc_buffer"sv,
      "virtual_sink"sv,
      "vk_quality"sv,
      "vk_rc_mode"sv,
      "vk_tune"sv,
      "vrr_source_pacing"sv,
      "webrtc_browser_streaming"sv,
      "vt_coder"sv,
      "vt_realtime"sv,
      "vt_software"sv,
      "wan_encryption_mode"sv,
      "wire_pacing"sv,
      "wire_pacing_headroom"sv,
    };

    bool validate_safe_string(std::string_view key, const nlohmann::json &value, std::string &error) {
      if (!value.is_string()) {
        error = std::string {key} + " must be a string";
        return false;
      }

      const auto text = value.get<std::string>();
      if (has_line_break_or_nul(text)) {
        error = std::string {key} + " contains disallowed control characters";
        return false;
      }

      return true;
    }

    bool validate_scalar_or_nested_strings(const nlohmann::json &value, std::string &error, std::string_view path) {
      if (value.is_string()) {
        return validate_safe_string(path, value, error);
      }

      if (value.is_array()) {
        for (const auto &entry : value) {
          if (!validate_scalar_or_nested_strings(entry, error, path)) {
            return false;
          }
        }
      } else if (value.is_object()) {
        for (const auto &[nested_key, nested_value] : value.items()) {
          if (has_line_break_or_nul(nested_key)) {
            error = std::string {path} + " contains an object key with disallowed control characters";
            return false;
          }
          if (!validate_scalar_or_nested_strings(nested_value, error, path)) {
            return false;
          }
        }
      }

      return true;
    }

    bool validate_array_of_strings(std::string_view key, const nlohmann::json &value, std::string &error) {
      if (!value.is_array()) {
        error = std::string {key} + " must be an array";
        return false;
      }

      for (const auto &entry : value) {
        if (!validate_safe_string(key, entry, error)) {
          return false;
        }
      }

      return true;
    }

    bool validate_non_negative_integer(std::string_view key, const nlohmann::json &value, std::string &error) {
      if (!value.is_number_integer()) {
        error = std::string {key} + " must be an integer";
        return false;
      }

      if (value.get<int64_t>() < 0) {
        error = std::string {key} + " must be non-negative";
        return false;
      }

      return true;
    }

    bool validate_command_array(std::string_view key, const nlohmann::json &value, std::string &error) {
      if (!value.is_array()) {
        error = std::string {key} + " must be an array";
        return false;
      }

      constexpr std::array allowed_command_keys {"do"sv, "undo"sv, "elevated"sv};
      for (const auto &entry : value) {
        if (!entry.is_object()) {
          error = std::string {key} + " entries must be objects";
          return false;
        }

        for (const auto &[command_key, command_value] : entry.items()) {
          if (!contains(allowed_command_keys, std::string_view {command_key})) {
            error = std::string {key} + " contains an unsupported field: " + command_key;
            return false;
          }

          if ((command_key == "do" || command_key == "undo") && !validate_safe_string(command_key, command_value, error)) {
            return false;
          }

          if (command_key == "elevated" && !command_value.is_boolean()) {
            error = std::string {key} + ".elevated must be a boolean";
            return false;
          }
        }
      }

      return true;
    }

    bool validate_env_object(const nlohmann::json &value, std::string &error) {
      if (!value.is_object()) {
        error = "env must be an object";
        return false;
      }

      for (const auto &[env_key, env_value] : value.items()) {
        if (!is_env_key(env_key)) {
          error = "env contains an invalid variable name: " + env_key;
          return false;
        }
        if (!validate_safe_string("env", env_value, error)) {
          return false;
        }
      }

      return true;
    }
  }  // namespace

  bool is_local_config_key(std::string_view key) {
    return key == "multiseat_enabled" || key == "multiseat_config" || key == "adaptive_bitrate_native_downward";
  }

  void preserve_local_config(const std::unordered_map<std::string, std::string> &existing,
    nlohmann::json &payload) {
    for (const auto *key : {"multiseat_enabled", "multiseat_config", "adaptive_bitrate_native_downward"}) {
      payload.erase(key);
      const auto found = existing.find(key);
      if (found != existing.end() && !found->second.empty()) payload[key] = found->second;
    }
  }

  bool validate_config_payload(const nlohmann::json &payload, std::string &error) {
    if (!payload.is_object()) {
      error = "Config payload must be a JSON object";
      return false;
    }

    for (const auto &[key, value] : payload.items()) {
      if (!is_safe_key(key)) {
        error = "Config key is not allowed: " + key;
        return false;
      }

      if (!contains(allowed_config_keys, std::string_view {key})) {
        error = "Unsupported config key: " + key;
        return false;
      }

      if ((key == "clear_ai_api_key" || key == "clear_steamgriddb_api_key") && !value.is_boolean()) {
        error = key + " must be a boolean";
        return false;
      }

      if (!validate_scalar_or_nested_strings(value, error, key)) {
        return false;
      }
    }

    return true;
  }

  void normalize_write_only_secret_payload(nlohmann::json &payload) {
    if (!payload.is_object()) {
      return;
    }

    const auto consume_clear_flag = [&](const char *flag, const char *secret) {
      const bool clear = payload.contains(flag) && payload[flag].is_boolean() && payload[flag].get<bool>();
      payload.erase(flag);

      if (clear) {
        payload[secret] = "";
        return;
      }

      const auto secret_it = payload.find(secret);
      if (secret_it != payload.end() && secret_it->is_string() && secret_it->get_ref<const std::string &>().empty()) {
        payload.erase(secret_it);
      }
    };

    // GET /api/config deliberately returns write-only secrets as empty strings.
    // Treat those placeholders as "unchanged" unless the corresponding explicit
    // clear flag is present, so full-document writers cannot erase credentials.
    consume_clear_flag("clear_ai_api_key", "ai_api_key");
    consume_clear_flag("clear_steamgriddb_api_key", "steamgriddb_api_key");

    const auto legacy_api_key = payload.find("api_key");
    if (legacy_api_key != payload.end() && legacy_api_key->is_string() && legacy_api_key->get_ref<const std::string &>().empty()) {
      payload.erase(legacy_api_key);
    }
  }

  nlohmann::json merge_config_patch(
    const std::unordered_map<std::string, std::string> &existing,
    const nlohmann::json &patch
  ) {
    static constexpr std::array<std::string_view, 3> write_only_secret_keys {"ai_api_key", "api_key", "steamgriddb_api_key"};
    const auto is_secret = [&](std::string_view key) {
      return std::find(write_only_secret_keys.begin(), write_only_secret_keys.end(), key) != write_only_secret_keys.end();
    };
    nlohmann::json merged = nlohmann::json::object();
    for (const auto &[key, value] : existing) {
      if (!value.empty()) {
        merged[key] = value;
      }
    }
    if (!patch.is_object()) {
      return merged;
    }
    for (const auto &[key, value] : patch.items()) {
      const bool emptied = value.is_null() || (value.is_string() && value.get_ref<const std::string &>().empty());
      if (emptied) {
        merged.erase(key);
        if (value.is_string() && is_secret(key)) {
          merged[key] = "";
        }
        continue;
      }
      merged[key] = value;
    }
    return merged;
  }

  static bool validate_app_fields(const nlohmann::json &payload, std::string &error,
                                  bool saved_catalog_source, bool saved_game_category) {
    if (!payload.is_object()) {
      error = "App payload must be a JSON object";
      return false;
    }

    constexpr std::array string_keys {
      "cmd"sv,
      "gamepad"sv,
      "id"sv,
      "image-path"sv,
      "name"sv,
      "output"sv,
      "steam-appid"sv,
      "working-dir"sv,
    };
    constexpr std::array bool_keys {
      "allow-client-commands"sv,
      "auto-detach"sv,
      "elevated"sv,
      "exclude-global-prep-cmd"sv,
      "exclude-global-state-cmd"sv,
      "launching"sv,
      "per-client-app-identity"sv,
      "terminate-on-pause"sv,
      "use-app-identity"sv,
      "close-desktop-steam-for-private"sv,
      "leave-game-mode-before-launch"sv,
      "desktop-mirror"sv,
      "virtual-display"sv,
      "virtual-display-primary"sv,
      "wait-all"sv,
    };
    constexpr std::array int_keys {
      "exit-timeout"sv,
      "index"sv,
      "last-launched"sv,
      "scale-factor"sv,
    };
    constexpr std::array source_values {
      ""sv,
      "emulator"sv,
      "epic_launcher"sv,
      "heroic"sv,
      "lutris"sv,
      "manual"sv,
      "steam"sv,
    };
    constexpr std::array category_values {
      ""sv,
      "cinematic"sv,
      "desktop"sv,
      "fast_action"sv,
      "unknown"sv,
      "vr"sv,
    };

    for (const auto &[key, value] : payload.items()) {
      if (!is_safe_key(key)) {
        error = "App key is not allowed: " + key;
        return false;
      }

      const auto key_view = std::string_view {key};
      if (key == "launch-as") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }
        if (!contains(proc::launch_as_values, std::string_view {value.get<std::string>()})) {
          error = "launch-as must be host_default, headless_stream, windowed_stream, gamescope_stream, "
                  "host_virtual_display, desktop_takeover or desktop_display";
          return false;
        }
        continue;
      }
      if (key == "launch-as-basis") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }
        if (!contains(proc::launch_as_basis_values, std::string_view {value.get<std::string>()})) {
          error = "launch-as-basis must be none, desktop-mirror, virtual-display or both";
          return false;
        }
        continue;
      }
      if (key == "desktop-steam-lifetime") {
        if (!validate_safe_string(key, value, error)) return false;
        const auto policy = value.get<std::string>();
        if (policy != "inherit" && policy != "keep" && policy != "close") {
          error = "desktop-steam-lifetime must be inherit, keep or close";
          return false;
        }
        continue;
      }
      if (key == "steam-launch-mode") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }

        const auto mode = value.get<std::string>();
        if (mode != "direct" && mode != "big-picture") {
          error = "steam-launch-mode must be direct or big-picture";
          return false;
        }
        continue;
      }

      if (contains(string_keys, key_view)) {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }
        continue;
      }

      if (contains(bool_keys, key_view)) {
        if (!value.is_boolean()) {
          error = key + " must be a boolean";
          return false;
        }
        continue;
      }

      if (contains(int_keys, key_view)) {
        if (!validate_non_negative_integer(key, value, error)) {
          return false;
        }
        continue;
      }

      if (key == "uuid") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }

        const auto uuid = value.get<std::string>();
        if (!uuid.empty() && !is_uuid(uuid)) {
          error = "uuid must be a valid UUID";
          return false;
        }
        continue;
      }

      if (key == "prep-cmd" || key == "state-cmd") {
        if (!validate_command_array(key, value, error)) {
          return false;
        }
        continue;
      }

      if (key == "detached" || key == "genres") {
        if (!validate_array_of_strings(key, value, error)) {
          return false;
        }
        continue;
      }

      if (key == "env") {
        if (!validate_env_object(value, error)) {
          return false;
        }
        continue;
      }

      if (key == "source") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }

        if (!contains(source_values, std::string_view {value.get_ref<const std::string &>()}) &&
            !(saved_catalog_source && value == "catalog")) {
          error = "source must be one of manual, steam, lutris, heroic, emulator, or epic_launcher";
          return false;
        }
        continue;
      }

      if (key == "game-category") {
        if (!validate_safe_string(key, value, error)) {
          return false;
        }

        if (!contains(category_values, std::string_view {value.get_ref<const std::string &>()}) &&
            !(saved_game_category && value == "game")) {
          error = "game-category is not recognized";
          return false;
        }
        continue;
      }

      if (!validate_scalar_or_nested_strings(value, error, key)) {
        return false;
      }
    }

    return true;
  }

  bool validate_app_payload(const nlohmann::json &payload, std::string &error) {
    return validate_app_fields(payload, error, false, false);
  }

  bool prepare_app_payload_for_save(nlohmann::json &payload, const nlohmann::json &saved_apps, std::string &error) {
    const auto uuid = payload.find("uuid");
    const nlohmann::json *saved = nullptr;
    if (uuid != payload.end() && uuid->is_string() && !uuid->get_ref<const std::string &>().empty()) {
      for (const auto &row : saved_apps) {
        const auto id = row.find("uuid");
        if (id == row.end() || *id != *uuid) continue;
        if (saved) {
          error = "More than one saved application has this UUID";
          return false;
        }
        saved = &row;
      }
    }
    if (!saved) return validate_app_payload(payload, error);

    const bool saved_game = saved->value("game-category", nlohmann::json(nullptr)) == "game";
    const bool catalog = saved->value("source", nlohmann::json(nullptr)) == "catalog";
    if (catalog) {
      for (const auto *key : {"catalog-source-id", "catalog-record-id"}) {
        const auto id = saved->find(key);
        if (id == saved->end() || !id->is_string() || id->get_ref<const std::string &>().empty()) {
          error = "The saved catalog source binding is incomplete";
          return false;
        }
      }
      if (!saved->contains("catalog-launch") || !saved->at("catalog-launch").is_object()) {
        error = "The saved catalog launch binding is incomplete";
        return false;
      }
    }
    if (!validate_app_fields(payload, error, catalog, saved_game)) return false;

    // An API 2 import owns both the typed target and its executable projection.
    // Older editors can omit these fields. A stale or changed route needs a new review.
    if (catalog) {
      // The editor initializes unused command controls even when the importer
      // saved only the other form. Preserve the original field presence.
      if (!saved->contains("cmd") && payload.contains("cmd") && payload.at("cmd") == "") {
        payload.erase("cmd");
      }
      const auto detached = payload.find("detached");
      if (!saved->contains("detached") && detached != payload.end() && detached->is_array() && detached->empty()) {
        payload.erase(detached);
      }
      constexpr std::array binding_keys {"source", "catalog-source-id", "catalog-record-id", "catalog-launch", "cmd", "detached"};
      for (const auto *key : binding_keys) {
        const auto submitted = payload.find(key);
        const auto original = saved->find(key);
        if (submitted != payload.end() && (original == saved->end() || *submitted != *original)) {
          error = "The saved catalog binding changed. Reopen the game and review its launch target.";
          return false;
        }
      }
      for (const auto *key : binding_keys) {
        if (saved->contains(key) && !payload.contains(key)) payload[key] = saved->at(key);
      }
    }
    if (saved_game && !payload.contains("game-category")) payload["game-category"] = "game";
    return true;
  }

  std::span<const std::string_view> response_only_config_keys() {
    return response_only_config_keys_list;
  }

  bool is_response_only_config_key(const std::string_view key) {
    return std::ranges::binary_search(response_only_config_keys_list, key);
  }

  std::vector<std::string> changed_config_keys(const std::unordered_map<std::string, std::string> &before,
                                               const std::unordered_map<std::string, std::string> &after) {
    std::vector<std::string> changed;
    const auto value_in = [](const std::unordered_map<std::string, std::string> &vars, const std::string &key) {
      const auto it = vars.find(key);
      return it == vars.end() ? std::string_view {} : std::string_view {it->second};
    };
    for (const auto &[key, value] : before) {
      if (value_in(after, key) != std::string_view {value}) {
        changed.push_back(key);
      }
    }
    for (const auto &[key, value] : after) {
      if (!before.contains(key) && !value.empty()) {
        changed.push_back(key);
      }
    }
    std::sort(changed.begin(), changed.end());
    return changed;
  }

  bool is_ai_config_key(std::string_view key) {
    static constexpr std::array keys {
      std::string_view {"ai_enabled"},
      std::string_view {"ai_provider"},
      std::string_view {"ai_model"},
      std::string_view {"ai_auth_mode"},
      std::string_view {"ai_api_key"},
      std::string_view {"ai_base_url"},
      std::string_view {"ai_use_subscription"},
      std::string_view {"ai_codex_home"},
      std::string_view {"ai_timeout_ms"},
      std::string_view {"ai_cache_ttl_hours"},
    };
    return std::find(keys.begin(), keys.end(), key) != keys.end();
  }

  bool is_live_applied_config_key(std::string_view key) {
    // Update Center reads this preference from GET /api/config on each check.
    if (key == "notify_pre_releases") return true;
    return is_ai_config_key(key) || key == "steamgriddb_api_key" || key == "adaptive_bitrate_enabled" ||
           key == "trusted_subnets" || key == "trusted_subnet_auto_pairing" ||
           key == "linux_virtual_display_backend";
  }

  bool config_change_requires_restart(const std::vector<std::string> &changed_keys) {
    return std::any_of(changed_keys.begin(), changed_keys.end(), [](const std::string &key) {
      return !is_live_applied_config_key(key);
    });
  }

  bool written_config_requires_restart(const std::unordered_map<std::string, std::string> &loaded,
                                       const std::unordered_map<std::string, std::string> &written) {
    return config_change_requires_restart(changed_config_keys(loaded, written));
  }
}  // namespace confighttp::validation
