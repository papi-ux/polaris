/**
 * @file tests/unit/test_confighttp_validation.cpp
 * @brief Test src/confighttp_validation.*.
 */
#include "../tests_common.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include <src/confighttp_validation.h>

TEST(AppLaunchAsValidationTests, AcceptsOnlyExactSharedModesAndLegacyBasis) {
  std::ifstream input(std::filesystem::path {POLARIS_SOURCE_DIR} / "tests/fixtures/app-launch-as-v1.json");
  ASSERT_TRUE(input.good());
  const auto fixture = nlohmann::json::parse(input);
  for (const auto &mode : fixture.at("values")) {
    std::string error;
    EXPECT_TRUE(confighttp::validation::validate_app_payload({{"name", "Fixture"}, {"launch-as", mode.at("id")}}, error)) << error;
  }
  for (const auto &bad : fixture.at("rejected")) {
    std::string error;
    EXPECT_FALSE(confighttp::validation::validate_app_payload({{"name", "Fixture"}, {"launch-as", bad}}, error)) << bad.dump();
    EXPECT_NE(error.find("launch-as"), std::string::npos) << bad.dump() << ": " << error;
  }
  for (const auto &basis : fixture.at("basis_values")) {
    std::string error;
    EXPECT_TRUE(confighttp::validation::validate_app_payload({{"name", "Fixture"}, {"launch-as-basis", basis}}, error)) << error;
  }
  for (const auto &bad : fixture.at("rejected_basis")) {
    std::string error;
    EXPECT_FALSE(confighttp::validation::validate_app_payload({{"name", "Fixture"}, {"launch-as-basis", bad}}, error)) << bad.dump();
    EXPECT_NE(error.find("launch-as-basis"), std::string::npos) << bad.dump() << ": " << error;
  }
  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_app_payload({{"name", "Legacy"}, {"desktop-mirror", true}, {"virtual-display", false}}, error)) << error;
}

TEST(ResponseOnlyConfigKeyTests, HostDefaultModeLabelsCannotBeWrittenBack) {
  EXPECT_TRUE(confighttp::validation::is_response_only_config_key("host_default_stream_path_id"));
  EXPECT_TRUE(confighttp::validation::is_response_only_config_key("host_default_stream_path_label"));
  std::string error;
  // Full-config saves remove response-only keys before validation; a direct
  // write containing a derived label must also remain inadmissible.
  EXPECT_FALSE(confighttp::validation::validate_config_payload({
    {"host_default_stream_path_id", "headless_stream"},
    {"host_default_stream_path_label", "Private Stream"},
  }, error)) << error;
}

TEST(ConfigValidationTests, RejectsConfigKeysThatCanBreakSerialization) {
  nlohmann::json payload = {
    {"safe_key", "ok"},
    {"bad\nkey", "oops"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
  EXPECT_NE(error.find("Config key is not allowed"), std::string::npos);
}

TEST(ConfigValidationTests, RejectsConfigValuesWithEmbeddedLineBreaks) {
  nlohmann::json payload = {
    {"output_name", "line1\nline2"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
  EXPECT_NE(error.find("contains disallowed control characters"), std::string::npos);
}

TEST(ConfigValidationTests, RejectsUnsupportedConfigKeys) {
  nlohmann::json payload = {
    {"definitely_not_a_real_config_key", "value"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
  EXPECT_NE(error.find("Unsupported config key"), std::string::npos);
}

TEST(ConfigValidationTests, AcceptsVrrSourcePacingAndStillRejectsUnknownKeys) {
  for (const auto *value : {"enabled", "disabled"}) {
    nlohmann::json payload = {{"vrr_source_pacing", value}};
    std::string error;
    EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;

    payload["definitely_not_a_real_config_key"] = "value";
    error.clear();
    EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
    EXPECT_EQ(error, "Unsupported config key: definitely_not_a_real_config_key");
  }
}

TEST(ConfigValidationTests, AcceptsAiApiKeyClearForPersistence) {
  nlohmann::json payload = {
    {"ai_api_key", ""},
    {"clear_ai_api_key", true}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;
}

TEST(ConfigValidationTests, RejectsNonBooleanAiApiKeyClearFlag) {
  nlohmann::json payload = {
    {"clear_ai_api_key", "true"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
  EXPECT_NE(error.find("clear_ai_api_key must be a boolean"), std::string::npos);
}

TEST(ConfigValidationTests, RejectsNonBooleanSteamGridDbApiKeyClearFlag) {
  nlohmann::json payload = {
    {"clear_steamgriddb_api_key", "true"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_config_payload(payload, error));
  EXPECT_NE(error.find("clear_steamgriddb_api_key must be a boolean"), std::string::npos);
}

TEST(ConfigValidationTests, RedactedSecretPlaceholdersPreserveExistingSecrets) {
  nlohmann::json payload = {
    {"api_key", ""},
    {"ai_api_key", ""},
    {"steamgriddb_api_key", ""},
    {"clear_ai_api_key", false},
    {"clear_steamgriddb_api_key", false},
    {"sunshine_name", "Updated host"}
  };

  confighttp::validation::normalize_write_only_secret_payload(payload);

  EXPECT_FALSE(payload.contains("api_key"));
  EXPECT_FALSE(payload.contains("ai_api_key"));
  EXPECT_FALSE(payload.contains("steamgriddb_api_key"));
  EXPECT_FALSE(payload.contains("clear_ai_api_key"));
  EXPECT_FALSE(payload.contains("clear_steamgriddb_api_key"));
  EXPECT_EQ(payload.at("sunshine_name"), "Updated host");
}

TEST(ConfigValidationTests, ExplicitSecretClearFlagsWinOverPlaceholders) {
  nlohmann::json payload = {
    {"ai_api_key", "replacement-that-must-not-survive"},
    {"steamgriddb_api_key", "replacement-that-must-not-survive"},
    {"clear_ai_api_key", true},
    {"clear_steamgriddb_api_key", true}
  };

  confighttp::validation::normalize_write_only_secret_payload(payload);

  EXPECT_EQ(payload.at("ai_api_key"), "");
  EXPECT_EQ(payload.at("steamgriddb_api_key"), "");
  EXPECT_FALSE(payload.contains("clear_ai_api_key"));
  EXPECT_FALSE(payload.contains("clear_steamgriddb_api_key"));
}

TEST(ConfigValidationTests, NonEmptySecretReplacementsRemainExplicit) {
  nlohmann::json payload = {
    {"api_key", "legacy-new"},
    {"ai_api_key", "ai-new"},
    {"steamgriddb_api_key", "sgdb-new"}
  };

  confighttp::validation::normalize_write_only_secret_payload(payload);

  EXPECT_EQ(payload.at("api_key"), "legacy-new");
  EXPECT_EQ(payload.at("ai_api_key"), "ai-new");
  EXPECT_EQ(payload.at("steamgriddb_api_key"), "sgdb-new");
}

TEST(ConfigValidationTests, AcceptsBrowserStreamPrimaryAndDeprecatedAliasKeys) {
  nlohmann::json payload = {
    {"browser_streaming", "enabled"},
    {"webrtc_browser_streaming", "disabled"}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;
}

TEST(ConfigValidationTests, AcceptsNvencSplitEncodeModeConfigKey) {
  nlohmann::json payload = {
    {"nvenc_split_encode_mode", "disabled"}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;
}

TEST(ConfigValidationTests, AcceptsClientGamepadSeatIsolationConfigKey) {
  nlohmann::json payload = {
    {"client_gamepad_seat_isolation", "enabled"}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;
}

TEST(ConfigValidationTests, AcceptsExplicitMoonlightMultiseatInputKey) {
  nlohmann::json payload = {
    {"multiseat_moonlight_input", "enabled"}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload(payload, error)) << error;
}

TEST(ResponseOnlyConfigKeyTests, CoversEveryKeyTheLegacyListsScrubbed) {
  // Union of the two lists previously hardcoded in confighttp.cpp (saveConfig)
  // and config.cpp (apply_config). Removing any of these from the canonical
  // list would let derived state leak back into the config file.
  constexpr std::array legacy_keys {
    "ai_auto_quality_enabled",
    "client_settings_authority",
    "client_settings_available",
    "client_settings_effective_stream_display_mode",
    "client_settings_effective_stream_display_mode_label",
    "client_settings_endpoint",
    "client_settings_endpoint_base_url",
    "client_settings_endpoint_https_port",
    "client_settings_endpoint_origin",
    "client_settings_endpoint_path",
    "client_settings_endpoint_same_origin",
    "client_settings_endpoint_url",
    "client_settings_live_fields",
    "client_settings_relaunch_required",
    "client_settings_restart_fields",
    "client_settings_stream_display_mode",
    "client_settings_stream_display_mode_label",
    "client_settings_sync_mode",
    "client_settings_v1",
    "has_ai_api_key",
    "has_api_key",
    "has_steamgriddb_api_key",
    "platform",
    "runtime_backend",
    "runtime_effective_headless",
    "runtime_gpu_native_override_active",
    "runtime_requested_headless",
    "status",
    "stream_display_mode",
    "stream_display_mode_options",
    "vdisplayAvailable",
    "vdisplayBackend",
    "vdisplayStatus",
    "version",
  };

  for (const auto key : legacy_keys) {
    EXPECT_TRUE(confighttp::validation::is_response_only_config_key(key)) << key;
  }
}

TEST(ResponseOnlyConfigKeyTests, ScrubsStreamPathIdentityAndSelfDescribingKeys) {
  // getConfig emits these, but before the canonical list neither C++ scrub
  // covered them, so a full-config POST persisted them into the config file.
  EXPECT_TRUE(confighttp::validation::is_response_only_config_key("stream_path_id"));
  EXPECT_TRUE(confighttp::validation::is_response_only_config_key("stream_path_label"));
  EXPECT_TRUE(confighttp::validation::is_response_only_config_key("config_response_only_keys"));
}

TEST(ResponseOnlyConfigKeyTests, LeavesRealConfigKeysWritable) {
  // The GameStream sync-field name ai_auto_quality_enabled is response-only,
  // but the config keys behind it must stay writable.
  constexpr std::array writable_keys {
    "adaptive_bitrate_enabled",
    "ai_enabled",
    "audio_sink",
    "fallback_mode",
    "linux_stream_mode",
    "max_bitrate",
  };

  for (const auto key : writable_keys) {
    EXPECT_FALSE(confighttp::validation::is_response_only_config_key(key)) << key;
  }
}

TEST(ResponseOnlyConfigKeyTests, ListStaysSortedAndUnique) {
  const auto keys = confighttp::validation::response_only_config_keys();
  EXPECT_TRUE(std::ranges::is_sorted(keys));
  EXPECT_EQ(std::ranges::adjacent_find(keys), keys.end());
}

TEST(AppValidationTests, AcceptsAWellFormedAppPayload) {
  nlohmann::json payload = {
    {"name", "Nova"},
    {"uuid", "12345678-1234-1234-1234-1234567890ab"},
    {"cmd", "/usr/bin/steam"},
    {"auto-detach", true},
    {"wait-all", true},
    {"exit-timeout", 5},
    {"scale-factor", 100},
    {"env", {{"MANGOHUD", "1"}}},
    {"prep-cmd", {{{"do", "echo start"}, {"undo", "echo stop"}, {"elevated", false}}}},
    {"detached", {"mangohud --dlsym"}},
    {"game-category", "fast_action"},
    {"source", "manual"}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_app_payload(payload, error)) << error;
}

TEST(AppValidationTests, RejectsMalformedUuidValues) {
  nlohmann::json payload = {
    {"name", "Broken App"},
    {"uuid", "not-a-uuid"}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_app_payload(payload, error));
  EXPECT_NE(error.find("valid UUID"), std::string::npos);
}

TEST(AppValidationTests, RejectsInvalidEnvironmentVariables) {
  nlohmann::json payload = {
    {"name", "Broken App"},
    {"env", {{"BAD-KEY", "1"}}}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_app_payload(payload, error));
  EXPECT_NE(error.find("invalid variable name"), std::string::npos);
}

TEST(AppValidationTests, RejectsUnexpectedCommandShapes) {
  nlohmann::json payload = {
    {"name", "Broken App"},
    {"prep-cmd", {{{"do", "echo hi"}, {"shell", "bash"}}}}
  };

  std::string error;
  EXPECT_FALSE(confighttp::validation::validate_app_payload(payload, error));
  EXPECT_NE(error.find("unsupported field"), std::string::npos);
}

TEST(ConfigValidationTests, PatchMergeKeepsUnmentionedKeysAndDropsEmptiedOnes) {
  // Both POST and PATCH preserve unmentioned keys. Found the hard way when
  // the old single-key POST behavior truncated a live
  // config to two lines.
  const std::unordered_map<std::string, std::string> existing {
    {"port", "47989"},
    {"encoder", "nvenc"},
    {"steamgriddb_api_key", "kept-secret"},
    {"already_blank", ""},
  };
  const nlohmann::json patch {
    {"encoder", "vaapi"},
    {"port", nullptr},
    {"max_sessions", 2},
    {"headless_mode", ""},
  };
  const auto merged = confighttp::validation::merge_config_patch(existing, patch);
  EXPECT_EQ(merged.value("encoder", ""), "vaapi");
  EXPECT_FALSE(merged.contains("port"));
  EXPECT_EQ(merged.value("max_sessions", 0), 2);
  EXPECT_EQ(merged.value("steamgriddb_api_key", ""), "kept-secret");
  EXPECT_FALSE(merged.contains("already_blank"));
  EXPECT_FALSE(merged.contains("headless_mode"));
}

TEST(ConfigValidationTests, PatchMergeClearsASecretOnlyThroughAnExplicitEmptyValue) {
  const std::unordered_map<std::string, std::string> existing {
    {"steamgriddb_api_key", "old-secret"},
    {"ai_api_key", "other-secret"},
    {"port", "47989"},
  };
  // After normalize_write_only_secret_payload, an empty secret means "clear".
  const nlohmann::json patch {{"steamgriddb_api_key", ""}, {"port", ""}};
  const auto merged = confighttp::validation::merge_config_patch(existing, patch);
  ASSERT_TRUE(merged.contains("steamgriddb_api_key"));
  EXPECT_EQ(merged["steamgriddb_api_key"], "");
  EXPECT_EQ(merged.value("ai_api_key", ""), "other-secret");
  EXPECT_FALSE(merged.contains("port"));
}

TEST(ConfigValidationTests, NativeDownwardOptInCannotBeWrittenThroughGenericSettings) {
  EXPECT_TRUE(confighttp::validation::is_local_config_key("adaptive_bitrate_native_downward"));
  for (const auto &value : {nlohmann::json(true), nlohmann::json(false),
         nlohmann::json("true"), nlohmann::json("false"), nlohmann::json(nullptr), nlohmann::json("")}) {
    std::string error;
    EXPECT_FALSE(confighttp::validation::validate_config_payload({
      {"sunshine_name", "After"}, {"adaptive_bitrate_native_downward", value}
    }, error));
  }
}

TEST(ConfigValidationTests, SettingsSavePreservesTheConfigFileNativeDownwardOptIn) {
  const nlohmann::json patch {{"sunshine_name", "After"}};
  std::string error;
  ASSERT_TRUE(confighttp::validation::validate_config_payload(patch, error)) << error;
  for (const auto *value : {"true", "false"}) {
    const std::unordered_map<std::string, std::string> existing {
      {"sunshine_name", "Before"}, {"adaptive_bitrate_native_downward", value}
    };
    // Match write_config_tree: partial merge first, then preserve local keys.
    auto persisted = confighttp::validation::merge_config_patch(existing, patch);
    confighttp::validation::preserve_local_config(existing, persisted);
    EXPECT_EQ(persisted.at("adaptive_bitrate_native_downward"), value);
    EXPECT_EQ(persisted.at("sunshine_name"), "After");
  }
  auto persisted = confighttp::validation::merge_config_patch({}, patch);
  confighttp::validation::preserve_local_config({}, persisted);
  EXPECT_FALSE(persisted.contains("adaptive_bitrate_native_downward"));
}


TEST(ConfigValidationTests, AcceptsVaapiSessionControlKeysForPersistence) {
  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_config_payload({
    {"vaapi_quality", "balanced"}, {"vaapi_rc", "vbr"},
    {"vaapi_blbrc", "enabled"}, {"vaapi_strict_rc_buffer", "disabled"}
  }, error)) << error;
}

TEST(ConfigValidationTests, SpacesOwnershipCannotBeChangedThroughGenericSettings) {
  for (const auto *key : {"multiseat_enabled", "multiseat_config"}) {
    EXPECT_TRUE(confighttp::validation::is_local_config_key(key));
    for (const auto &value : {nlohmann::json(true), nlohmann::json(false),
           nlohmann::json(nullptr), nlohmann::json(""), nlohmann::json("/tmp/other.json")}) {
      std::string error;
      EXPECT_FALSE(confighttp::validation::validate_config_payload({{key, value}}, error));
    }
  }
  EXPECT_FALSE(confighttp::validation::is_local_config_key("sunshine_name"));
}

TEST(ConfigValidationTests, SettingsSavePreservesOnlyExistingSpacesOwnership) {
  const std::unordered_map<std::string, std::string> existing {
    {"multiseat_enabled", "true"}, {"multiseat_config", "/private/controller.json"},
    {"sunshine_name", "Before"}
  };
  for (auto payload : {nlohmann::json{{"sunshine_name", "After"}},
         nlohmann::json{{"sunshine_name", "After"}, {"multiseat_enabled", false},
           {"multiseat_config", nullptr}}}) {
    confighttp::validation::preserve_local_config(existing, payload);
    EXPECT_EQ(payload.at("multiseat_enabled"), "true");
    EXPECT_EQ(payload.at("multiseat_config"), "/private/controller.json");
    EXPECT_EQ(payload.at("sunshine_name"), "After");
    confighttp::validation::preserve_local_config({}, payload);
    EXPECT_EQ(payload, (nlohmann::json{{"sunshine_name", "After"}}));
  }
}

TEST(AppValidationTests, AcceptsAnEmulatorSourceWithItsRomKeys) {
  nlohmann::json payload {
    {"name", "Game One"},
    {"cmd", "eden -f -g '/roms/Game One (USA).nsp'"},
    {"source", "emulator"},
    {"emulator", "eden"},
    {"rom-folder", "folder-id"},
    {"rom-path", "/roms/Game One (USA).nsp"},
    {"gamepad", "switch"}
  };
  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_app_payload(payload, error)) << error;

  payload["source"] = "retroarch";
  EXPECT_FALSE(confighttp::validation::validate_app_payload(payload, error));
  EXPECT_NE(error.find("emulator"), std::string::npos) << error;
}

TEST(AppValidationTests, AcceptsAnUnchangedImportedEpicApp) {
  // The editor posts the imported app back even when no field was changed.
  const nlohmann::json payload {
    {"name", "Alan Wake 2"},
    {"uuid", "12345678-1234-1234-1234-1234567890ab"},
    {"source", "epic_launcher"},
    {"epic-namespace", "sandbox"},
    {"epic-item-id", "catalog"},
    {"epic-artifact-id", "artifact"},
    {"cmd", ""},
    {"detached", nlohmann::json::array()},
    {"auto-detach", true},
    {"wait-all", true},
    {"exit-timeout", 5},
    {"exclude-global-prep-cmd", true},
    {"launch-as", "desktop_display"},
    {"launch-as-basis", "desktop-mirror"},
    {"desktop-mirror", true},
    {"virtual-display", false}
  };

  std::string error;
  EXPECT_TRUE(confighttp::validation::validate_app_payload(payload, error)) << error;
}

TEST(AppValidationTests, RejectsUnknownUnsafeAndNonStringSources) {
  for (const auto &source : std::vector<nlohmann::json> {
         "unknown", "epic", "epic-launcher", "Epic_Launcher", "epic_launcher ",
         "epic_launcher\n", "epic_launcher\r", std::string("epic_launcher\0suffix", 20),
         nullptr, true, 1, nlohmann::json::array({"epic_launcher"}),
         nlohmann::json::object({{"provider", "epic_launcher"}})}) {
    std::string error;
    EXPECT_FALSE(confighttp::validation::validate_app_payload({{"name", "Alan Wake 2"}, {"source", source}}, error)) << source.dump();
    EXPECT_NE(error.find("source"), std::string::npos) << source.dump() << ": " << error;
  }
}

TEST(ConfigLiveApplyTests, ChangedKeysTreatAMissingKeyAsEmpty) {
  const std::unordered_map<std::string, std::string> before {
    {"port", "47989"}, {"steamgriddb_api_key", "old"}, {"ai_model", "gpt-5.6-luna"}, {"capture", "kms"}, {"ai_codex_home", ""}};
  const std::unordered_map<std::string, std::string> after {
    {"port", "47989"}, {"steamgriddb_api_key", "new"}, {"capture", "kms"}, {"ai_enabled", "enabled"}};
  EXPECT_EQ(confighttp::validation::changed_config_keys(before, after),
    (std::vector<std::string> {"ai_enabled", "ai_model", "steamgriddb_api_key"}));
  EXPECT_TRUE(confighttp::validation::changed_config_keys(before, before).empty());
}

TEST(ConfigLiveApplyTests, OnlyKeysTheHostAppliesLiveSkipTheRestart) {
  using confighttp::validation::config_change_requires_restart;
  EXPECT_FALSE(config_change_requires_restart({}));
  EXPECT_FALSE(config_change_requires_restart({"steamgriddb_api_key"}));
  EXPECT_FALSE(config_change_requires_restart({"notify_pre_releases"}));
  EXPECT_TRUE(config_change_requires_restart({"notify_pre_releases", "capture"}));
  EXPECT_FALSE(config_change_requires_restart({"adaptive_bitrate_enabled", "ai_api_key", "ai_auth_mode", "ai_base_url",
    "ai_cache_ttl_hours", "ai_codex_home", "ai_enabled", "ai_model", "ai_provider", "ai_timeout_ms", "ai_use_subscription"}));
  EXPECT_TRUE(config_change_requires_restart({"capture", "steamgriddb_api_key"}));
  EXPECT_TRUE(config_change_requires_restart({"port"}));
  // Read at each backend probe, and the probe cache drops a changed choice.
  EXPECT_FALSE(config_change_requires_restart({"linux_virtual_display_backend"}));
  EXPECT_FALSE(confighttp::validation::is_live_applied_config_key("ai_future_setting"));
}

TEST(ConfigLiveApplyTests, TheTrustedNetworkAppliesWithoutARestart) {
  using confighttp::validation::config_change_requires_restart;
  EXPECT_TRUE(confighttp::validation::is_live_applied_config_key("trusted_subnets"));
  EXPECT_TRUE(confighttp::validation::is_live_applied_config_key("trusted_subnet_auto_pairing"));
  EXPECT_FALSE(config_change_requires_restart({"trusted_subnet_auto_pairing", "trusted_subnets"}));
  EXPECT_TRUE(config_change_requires_restart({"encoder", "trusted_subnets"}));
  EXPECT_TRUE(config_change_requires_restart({"linux_stream_mode"}));
}

TEST(ConfigLiveApplyTests, RestartIsJudgedAgainstTheFileTheProcessLoaded) {
  using confighttp::validation::written_config_requires_restart;
  const std::unordered_map<std::string, std::string> loaded {{"encoder", "nvenc"}, {"port", "47989"}};
  EXPECT_FALSE(written_config_requires_restart(loaded, loaded));
  // An encoder change waits for a restart.
  auto written = loaded;
  written["encoder"] = "software";
  EXPECT_TRUE(written_config_requires_restart(loaded, written));
  // A later save that only adds a live key still says so: the encoder change is not live yet.
  written["steamgriddb_api_key"] = "key";
  EXPECT_TRUE(written_config_requires_restart(loaded, written));
  // Put back to what was loaded, only the live key is left changed, and that needs no restart.
  written["encoder"] = "nvenc";
  EXPECT_FALSE(written_config_requires_restart(loaded, written));
}

TEST(ConfigLiveApplyTests, SettingsSavesJudgeTheRestartAgainstTheLoadedFile) {
  // A save used to compare the file after it with the file before it, so saving a SteamGridDB key
  // after an unrestarted encoder change answered restart_required false and hid Restart Now.
  std::ifstream in(std::filesystem::path(POLARIS_SOURCE_DIR) / "src/confighttp.cpp");
  ASSERT_TRUE(in);
  const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto start = source.find("bool write_config_tree(");
  ASSERT_NE(start, std::string::npos);
  const auto end = source.find("\n  }\n", start);
  ASSERT_NE(end, std::string::npos);
  const auto body = source.substr(start, end - start);
  EXPECT_NE(body.find("config::loaded_config_file_vars()"), std::string::npos);
  EXPECT_NE(body.find("validation::written_config_requires_restart("), std::string::npos);
  EXPECT_EQ(body.find("config_change_requires_restart(changed)"), std::string::npos);
}

TEST(ConfigLiveApplyTests, PairingReadsTheTrustedNetworkThroughTheLockedAccessors) {
  // A save applies the trusted network while the pairing server's threads read it, so nvhttp
  // reads locked copies and the save hands the written values to the running host.
  const auto read = [](const char *file) {
    std::ifstream in(std::filesystem::path(POLARIS_SOURCE_DIR) / file);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  const auto nvhttp = read("src/nvhttp.cpp");
  ASSERT_FALSE(nvhttp.empty());
  EXPECT_EQ(nvhttp.find("config::nvhttp.trusted_subnets"), std::string::npos);
  EXPECT_EQ(nvhttp.find("config::nvhttp.trusted_subnet_auto_pairing"), std::string::npos);
  EXPECT_NE(nvhttp.find("config::trusted_subnets()"), std::string::npos);
  EXPECT_NE(nvhttp.find("config::trusted_subnet_auto_pairing()"), std::string::npos);

  const auto confighttp = read("src/confighttp.cpp");
  ASSERT_FALSE(confighttp.empty());
  EXPECT_EQ(confighttp.find("config::nvhttp.trusted_subnet"), std::string::npos);
  EXPECT_NE(confighttp.find("config::apply_trusted_network(written_vars);"), std::string::npos);
}

TEST(ConfigLiveApplyTests, SteamGridDbKeyIsReadThroughTheLockedAccessor) {
  // A saved key is applied while the streaming server's threads read it, so the
  // readers go through config::steamgriddb_api_key() instead of the field.
  for (const auto *file : {"src/confighttp.cpp", "src/nvhttp.cpp"}) {
    std::ifstream in(std::filesystem::path(POLARIS_SOURCE_DIR) / file);
    ASSERT_TRUE(in) << file;
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_EQ(source.find("config::sunshine.steamgriddb_api_key"), std::string::npos) << file;
    EXPECT_NE(source.find("config::steamgriddb_api_key()"), std::string::npos) << file;
  }
}

namespace {
  using nlohmann::json;

  json saved_catalog_game() {
    return {
      {"name", "Namesake"}, {"uuid", "1fa2b004-64a0-4ffb-a988-000000000042"},
      {"source", "catalog"}, {"game-category", "game"}, {"catalog-source-id", "sample-shelf"},
      {"catalog-record-id", "sample-edition"}, {"catalog-launch", {{"action", "desktop-id"}, {"target", "org.example.Sample.desktop"}}},
      {"cmd", ""}, {"detached", {"gtk-launch org.example.Sample.desktop"}},
      {"image-path", "fixture-cover.png"}, {"catalog-region", "original"}
    };
  }
}  // namespace

TEST(AppEditorCatalog, RegionEditRoundTripsTheHostCreatedClassificationAndRoute) {
  const auto imported = saved_catalog_game();
  const json namesake = {{"name", imported.at("name")}, {"source", "manual"},
    {"uuid", "1fa2b004-64a0-4ffb-a988-000000000043"}, {"image-path", "manual.png"}};
  const auto saved = json::array({namesake, imported});
  auto edit = imported;
  edit["catalog-region"] = "updated";
  auto expected = edit;
  std::string error;
  ASSERT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error)) << error;
  EXPECT_EQ(edit, expected);
  EXPECT_EQ(saved, json::array({namesake, imported}));

  for (const char *key : {"source", "cmd", "detached", "catalog-source-id", "catalog-record-id", "catalog-launch"}) {
    edit.erase(key);  // Older editors may omit fields owned by the host.
  }
  ASSERT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error)) << error;
  EXPECT_EQ(edit, expected);
}

TEST(AppEditorCatalog, EmptyEditorControlsPreserveTheImportedLaunchFieldsOnRename) {
  for (const std::string key : {"cmd", "detached"}) {
    SCOPED_TRACE(key);
    auto imported = saved_catalog_game();
    if (key == "detached") imported["cmd"] = "polaris --catalog-local-game fixture";
    imported.erase(key);
    const auto saved = json::array({imported});
    auto renamed = imported;
    renamed["name"] = "My Lantern Sprint";
    auto edit = renamed;
    edit[key] = key == "cmd" ? json("") : json::array();

    std::string error;
    ASSERT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error)) << error;
    EXPECT_EQ(edit, renamed);
    edit[key] = key == "cmd" ? json("another-entry") : json::array({"another-entry"});
    EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error));
  }
}

TEST(AppEditorCatalog, CatalogSourceCannotBeClaimedOrRetargetedByEditingMetadata) {
  const auto imported = saved_catalog_game();
  const json namesake = {{"name", imported.at("name")}, {"source", "manual"},
    {"uuid", "1fa2b004-64a0-4ffb-a988-000000000043"}};
  const auto saved = json::array({namesake, imported});
  std::string error;
  for (const auto &uuid : {std::string{}, namesake.at("uuid").get<std::string>(), std::string{"1fa2b004-64a0-4ffb-a988-000000000044"}}) {
    auto edit = imported;
    edit["uuid"] = uuid;
    edit["game-category"] = "cinematic";
    EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error));
  }
  const auto changes = json::object({
      {"source", "manual"}, {"cmd", "another-entry"}, {"detached", {"another-entry"}},
      {"catalog-launch", {{"action", "desktop-id"}, {"target", "org.example.Other.desktop"}}},
      {"catalog-source-id", "other-source"}, {"catalog-record-id", "other-record"}
    });
  for (const auto &[field, value] : changes.items()) {
    SCOPED_TRACE(field);
    auto edit = imported;
    edit[field] = value;
    EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error));
  }
  auto ambiguous = imported;
  EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(ambiguous, json::array({imported, imported}), error));
}

TEST(AppEditorCatalog, PreservesTheExistingValidationOfOrdinaryFields) {
  auto imported = saved_catalog_game();
  std::string error;
  auto saved = json::array({imported});
  auto edit = imported;
  edit["game-category"] = "invented";
  EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error));
  edit = imported;
  edit["exit-timeout"] = -1;
  EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error));
  edit = imported;
  edit["game-category"] = "cinematic";
  EXPECT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error)) << error;
  edit["source"] = "manual";
  edit["game-category"] = "game";
  EXPECT_FALSE(confighttp::validation::prepare_app_payload_for_save(edit, json::array(), error));
  edit["game-category"] = "vr";
  EXPECT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, json::array(), error)) << error;

  imported["source"] = "steam";  // Other confirmed imports can also carry the generic game category.
  imported.erase("catalog-launch");
  saved = json::array({imported});
  edit = imported;
  EXPECT_TRUE(confighttp::validation::prepare_app_payload_for_save(edit, saved, error)) << error;
}
