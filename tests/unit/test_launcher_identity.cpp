/**
 * @file tests/unit/test_launcher_identity.cpp
 * @brief Test the Lutris runner → platform/runtime mapping the library serves.
 */
#include <array>
#include <gtest/gtest.h>
#include <src/file_handler.h>
#include <src/library_catalog.h>
#include <src/process.h>
#include <src/uuid.h>

TEST(LauncherIdentityTests, RunnersThatDetermineTheAnswerAreMapped) {
  using proc::launcher_identity_from_lutris_runner;

  const auto wine = launcher_identity_from_lutris_runner("wine");
  EXPECT_EQ("windows", wine.platform);
  EXPECT_EQ("wine", wine.runtime);

  const auto proton = launcher_identity_from_lutris_runner("proton");
  EXPECT_EQ("windows", proton.platform);
  EXPECT_EQ("proton", proton.runtime);

  const auto umu = launcher_identity_from_lutris_runner("umu");
  EXPECT_EQ("windows", umu.platform);
  EXPECT_EQ("umu", umu.runtime);

  const auto native = launcher_identity_from_lutris_runner("linux");
  EXPECT_EQ("linux", native.platform);
  EXPECT_EQ("native", native.runtime);
}

TEST(LauncherIdentityTests, TheSteamRunnerNamesARuntimeButNoPlatform) {
  // Lutris' steam runner launches native and Proton titles alike, so claiming
  // a platform would be a guess.
  const auto steam = proc::launcher_identity_from_lutris_runner("steam");
  EXPECT_TRUE(steam.platform.empty());
  EXPECT_EQ("steam", steam.runtime);
}

TEST(LauncherIdentityTests, UnknownStaysEmptyRatherThanGuessed) {
  // Nova renders nothing for an empty value; a wrong badge in the library is
  // worse than a missing one.
  for (const auto runner : {"", "flatpak", "mame", "dosbox", "something-new"}) {
    SCOPED_TRACE(runner);
    const auto identity = proc::launcher_identity_from_lutris_runner(runner);
    EXPECT_TRUE(identity.platform.empty());
    EXPECT_TRUE(identity.runtime.empty());
  }
}

TEST(LauncherIdentityTests, InputIsNormalizedBeforeMapping) {
  const auto identity = proc::launcher_identity_from_lutris_runner("  Wine \n");
  EXPECT_EQ("windows", identity.platform);
  EXPECT_EQ("wine", identity.runtime);
}

TEST(LauncherIdentityTests, EmulatorEntriesNameTheirConsoleAndEmulator) {
  const auto eden = proc::launcher_identity_from_emulator("eden");
  EXPECT_EQ(eden.platform, "switch");
  EXPECT_EQ(eden.platform_label, "Nintendo Switch");
  EXPECT_EQ(eden.runtime, "eden");
  EXPECT_EQ(eden.runtime_label, "Eden");

  const auto duckstation = proc::launcher_identity_from_emulator(" DuckStation ");
  EXPECT_EQ(duckstation.platform, "psx");
  EXPECT_EQ(duckstation.platform_label, "PlayStation");
  EXPECT_EQ(duckstation.runtime, "duckstation");
  EXPECT_EQ(duckstation.runtime_label, "DuckStation");
}

TEST(LauncherIdentityTests, CustomAndUnknownEmulatorsStayHonest) {
  const auto custom = proc::launcher_identity_from_emulator("custom");
  EXPECT_TRUE(custom.platform.empty());
  EXPECT_TRUE(custom.platform_label.empty());
  EXPECT_EQ(custom.runtime, "custom");
  EXPECT_EQ(custom.runtime_label, "Custom emulator");

  for (const auto *unknown : {"", "ryujinx", "  "}) {
    const auto identity = proc::launcher_identity_from_emulator(unknown);
    EXPECT_TRUE(identity.platform.empty()) << unknown;
    EXPECT_TRUE(identity.platform_label.empty()) << unknown;
    EXPECT_TRUE(identity.runtime.empty()) << unknown;
    EXPECT_TRUE(identity.runtime_label.empty()) << unknown;
  }
}

TEST(LauncherIdentityTests, HeroicApiMetadataUsesExactStoredIdentityAndCurrentSettings) {
  game_library::heroic_runtime_snapshot_t snapshot {
    {{game_library::launcher_install_t::native, "epic", "SameId"}, {"linux", "native", ""}},
    {{game_library::launcher_install_t::flatpak, "epic", "SameId"}, {"windows", "proton", "GE-Proton"}},
    {{game_library::launcher_install_t::flatpak, "gog", "SameId"}, {"windows", "wine", "Wine-GE"}},
  };
  proc::ctx_t app {};
  app.source = "heroic";
  app.heroic_app_name = "SameId";
  app.heroic_store = "epic";
  app.heroic_runner = "legendary";
  app.heroic_install = "flatpak";
  EXPECT_EQ(proc::launcher_metadata_for_app(app, snapshot), (nlohmann::json {
    {"platform", "windows"}, {"runtime", "proton"}, {"runtime_label", "GE-Proton"}}));
  app.heroic_install = "native";
  EXPECT_EQ(proc::launcher_metadata_for_app(app, snapshot), (nlohmann::json {
    {"platform", "linux"}, {"runtime", "native"}}));
  app.heroic_install = "flatpak";
  app.heroic_store = "gog";
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, snapshot).empty());
  app.heroic_runner = "gog";
  EXPECT_EQ(proc::launcher_metadata_for_app(app, snapshot).at("runtime"), "wine");
  app.heroic_app_name.clear();
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, snapshot).empty()) << "the Heroic launcher has no game's runtime";
  app.heroic_app_name = "OtherId";
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, snapshot).empty());
  app.heroic_app_name = "../SameId";
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, snapshot).empty());
}

TEST(LauncherIdentityTests, HeroicApiLeavesUnknownFieldsAbsentAndUsesNovaPlatformIds) {
  game_library::heroic_runtime_snapshot_t snapshot {
    {{game_library::launcher_install_t::native, "gog", "123"}, {"mac", "", ""}},
  };
  proc::ctx_t app {};
  app.source = "heroic";
  app.heroic_app_name = "123";
  app.heroic_store = "gog";
  app.heroic_runner = "gog";
  app.heroic_install = "native";
  app.lutris_runner = "wine"; // Unrelated imported fields cannot supply a missing Heroic runtime.
  EXPECT_EQ(proc::launcher_metadata_for_app(app, snapshot), (nlohmann::json {{"platform", "macos"}}));
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, {}).empty());
}

TEST(LauncherIdentityTests, ReviewedHeroicPlatformSurvivesReloadInTheOrdinaryGameProjection) {
  using json = nlohmann::json;
  const auto path = std::filesystem::temp_directory_path() / (uuid_util::uuid_t::generate().string() + ".json");
  auto cleanup = util::fail_guard([&] { std::error_code ec; std::filesystem::remove(path, ec); });
  json saved = {{"version",15},{"apps",json::array()}};
  const std::array cases {
    std::pair{"WiN32","windows"}, std::pair{"linux","linux"}, std::pair{"mac","macos"},
    std::pair{"unknown",""}, std::pair{"",""}
  };
  for (const auto &[value, expected] : cases) {
    json row = {{"uuid",uuid_util::uuid_t::generate().string()},{"name","Namesake"},{"source","heroic"},
                {"heroic-app-name","Fixture"},{"heroic-store","epic"},{"heroic-runner","legendary"},
                {"heroic-install",std::string_view(expected) == "linux" ? "flatpak" : "native"},
                {"catalog-region","Player region"},{"catalog-platform","Player classification"}};
    if (*value) row["heroic-platform"] = value;
    saved["apps"].push_back(row);
  }
  const auto manual_id = uuid_util::uuid_t::generate().string();
  saved["apps"].push_back({{"uuid",manual_id},{"name","Manual"},{"source","manual"},{"heroic-platform","windows"}});
  const auto initial = saved.dump();
  file_handler::write_file(path.string().c_str(), initial);
  auto host = proc::parse(path.string());
  ASSERT_TRUE(host);
  const auto games = host->get_apps(library_catalog::state {});
  ASSERT_GE(games.size(), saved.at("apps").size());
  for (size_t i = 0; i < cases.size(); ++i) {
    ASSERT_EQ(games[i].uuid,saved.at("apps")[i].at("uuid").get<std::string>());
    EXPECT_EQ(games[i].catalog_metadata,(json{{"platform","Player classification"},{"region","Player region"}}));
    const auto expected = *cases[i].second ? json{{"platform",cases[i].second}} : json::object();
    EXPECT_EQ(proc::launcher_metadata_for_app(games[i], {}),expected);
  }
  ASSERT_EQ(games[cases.size()].uuid,manual_id);
  EXPECT_TRUE(proc::launcher_metadata_for_app(games[cases.size()], {}).empty());
  EXPECT_EQ(file_handler::read_file(path.string().c_str()), initial);
}

TEST(LauncherIdentityTests, SharedApiMetadataPreservesLutrisEmulatorAndManualFields) {
  proc::ctx_t app {};
  app.source = "lutris";
  app.lutris_runner = "wine";
  EXPECT_EQ(proc::launcher_metadata_for_app(app, {}), (nlohmann::json {
    {"platform", "windows"}, {"runtime", "wine"}}));
  app.source = "emulator";
  app.lutris_runner.clear();
  app.emulator = "eden";
  EXPECT_EQ(proc::launcher_metadata_for_app(app, {}), (nlohmann::json {
    {"platform", "switch"}, {"platform_label", "Nintendo Switch"}, {"runtime", "eden"},
    {"runtime_label", "Eden"}, {"emulator", "eden"}}));
  app.source = "manual";
  EXPECT_TRUE(proc::launcher_metadata_for_app(app, {}).empty());
}
