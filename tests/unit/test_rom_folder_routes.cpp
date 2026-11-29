/** @file Registered source routes preserve saved games when discovery is unavailable or a save is refused. */
#include "library_source_routes_fixture.h"

#include <tuple>

namespace {
  using namespace library_route_test;
  using RomFolderRoutes = LibrarySourceRoutes;

  TEST_F(RomFolderRoutes, ReportsUnavailableAndRefusesFolderChangesWithoutTouchingSavedRoms) {
    const fs::path folder = root / "ROMs";
    ASSERT_TRUE(fs::create_directory(folder));
    ASSERT_TRUE(private_state_file::write_atomic(folder / "Fixture.iso", "sample"));
    auto saved = initial_rows;
    saved.push_back({{"uuid", "20e96227-c0bc-4973-84d8-b2372aba604b"}, {"name", "Saved ROM"},
                     {"source", "emulator"}, {"emulator", "dolphin"}, {"rom-path", (folder / "Fixture.iso").string()},
                     {"cmd", "player-edited route"}, {"catalog-region", "Player Shelf"}});
    const auto library = json({{"env", json::object()}, {"apps", saved}}).dump(2);
    ASSERT_TRUE(private_state_file::write_atomic(apps, library));
    serve([&](const session_t &s) {
      EXPECT_EQ(s.request("GET", "/api/library/sources", nullptr, false).code, 401);
      const auto listing = s.request("GET", "/api/library/sources");
      ASSERT_EQ(listing.code, 200);
      EXPECT_EQ(listing.body.at("available"), false);
      EXPECT_EQ(listing.body.at("sources"), json::array());
      EXPECT_EQ(listing.body.at("presets"), json::array());
      expect_unavailable(s.request("POST", "/api/library/sources", {{"path", folder.string()}, {"emulator", "dolphin"}}));
      expect_unavailable(s.request("DELETE", "/api/library/sources/retained-folder"));
      const auto scan = s.request("GET", "/api/games/scan");
      ASSERT_EQ(scan.code, 200);
      EXPECT_EQ(scan.body.at("emulator_games"), json::array());
      const json rom = {{"source", "emulator"}, {"name", "Fixture"}, {"rom_path", (folder / "Fixture.iso").string()}};
      const auto refused_import = s.request("POST", "/api/games/import", {{"games", json::array({rom})}});
      EXPECT_EQ(refused_import.code, 400);
      EXPECT_EQ(refused_import.body.at("status"), false);
      EXPECT_EQ(bytes(apps), library);
      EXPECT_FALSE(fs::exists(sidecar));
      EXPECT_FALSE(fs::exists(config::sunshine.config_file));
    });
  }

  TEST_F(RomFolderRoutes, EmulatorInstallIsUnavailableAndLeavesEditedRoutesAlone) {
    serve([&](const session_t &s) {
      const json target = {{"emulator", "eden"}};
      const std::string path = "/api/library/emulators/install";
      EXPECT_EQ(s.request("POST", path, target, false).code, 401);
      EXPECT_EQ(s.request("POST", path, target, true, false).code, 403);
      expect_unavailable(s.request("POST", path, target));
      EXPECT_EQ(bytes(apps), before);
      EXPECT_FALSE(fs::exists(sidecar));
      EXPECT_FALSE(fs::exists(config::sunshine.config_file));
    });
  }

  TEST_F(RomFolderRoutes, RuntimeReviewNeedsAnOwnerAndExplicitFixedConfirmation) {
    serve([&](const session_t &s) {
      const std::string api = "/api/library/emulators";
      EXPECT_EQ(s.request("GET",api,nullptr,false).code,401);
      const auto inventory = s.request("GET",api);
      ASSERT_EQ(inventory.code,200);
      const auto &mgba = inventory.body.at("runtimes").at(0);
      EXPECT_EQ(mgba.at("id"),"mgba");
      EXPECT_EQ(mgba.at("package_id"),"io.mgba.mGBA");
      EXPECT_EQ(mgba.at("scope"),"user");
#ifndef __linux__
      EXPECT_EQ(mgba.at("state"), "unavailable");
#endif
      if (mgba.at("state") == "unavailable") {
        const auto denied = s.request("POST", api + "/install", {{"emulator", "mgba"}, {"confirm", true}});
        EXPECT_EQ(denied.code, 409);
        EXPECT_EQ(denied.body.at("code"), "runtime_unavailable");
        EXPECT_EQ(denied.body.at("error"), mgba.at("unavailable_reason"));
#ifdef __linux__
        EXPECT_TRUE(mgba.at("unavailable_reason") == "Install Flatpak on this host, then choose Check Again." ||
                    mgba.at("unavailable_reason") == "Run Polaris under the Linux account that will use mGBA, then check again.");
#else
        EXPECT_NE(mgba.at("unavailable_reason").get<std::string>().find("Add a Game Manually"), std::string::npos);
#endif
      }
      EXPECT_EQ(s.request("POST",api+"/install",{{"emulator","mgba"},{"confirm",true}},true,false).code,403);
      for (const auto &body : std::vector<json>{{{"emulator","mgba"}},{{"emulator","mgba"},{"confirm",false}},
             {{"emulator","mgba"},{"confirm","true"}},{{"emulator","mgba"},{"confirm",true},{"package","other.app"}}})
        EXPECT_EQ(s.request("POST",api+"/install",body).code,400);
      EXPECT_EQ(s.request("POST",api+"/cancel",{{"emulator","mgba"},{"generation","1"}}).code,400);
      EXPECT_EQ(s.request("POST",api+"/cancel",{{"emulator","mgba"},{"generation",1}}).code,409);
      EXPECT_EQ(bytes(apps),before);
      EXPECT_FALSE(fs::exists(sidecar));
    });
  }

  class ReviewedImportRoutes: public LibrarySourceRoutes, public ::testing::WithParamInterface<std::tuple<bool, bool>> {};

  TEST_P(ReviewedImportRoutes, ReadOnlyRefusesAndWritablePreservesModeAndIdentity) {
    const auto [staged, linked] = GetParam();
    const fs::path relative_target = fs::path {"player-library"} / "games.json";
    const fs::path target = linked ? root / relative_target : apps;
    if (linked) {
      fs::create_directory(target.parent_path());
      fs::rename(apps, target);
      fs::create_symlink(relative_target, apps);
    }
    const auto check_location = [&] {
      EXPECT_EQ(fs::is_symlink(fs::symlink_status(apps)), linked);
      if (linked) {
        EXPECT_EQ(fs::read_symlink(apps), relative_target);
        EXPECT_EQ(bytes(target), bytes(apps));
      }
    };
    serve([&](const session_t &s) {
      json reviewed;
      ASSERT_NO_FATAL_FAILURE(review_steam(root, s, reviewed));
      const auto discovery = s.catalog({{"action", "discover"}, {"id", "steam"}});
      ASSERT_EQ(discovery.code, 200) << discovery.body;
      const auto &records = discovery.body.at("records");
      ASSERT_EQ(records.size(), 2u);
      const auto &record = records.at(0);
      ASSERT_EQ(record.at("decision"), "import");
      const auto stage = std::find_if(reviewed.begin(), reviewed.end(), [&](const auto &game) {
        return game.at("appid") == record.at("legacy").at("appid");
      });
      ASSERT_NE(stage, reviewed.end());
      const auto confirm = [&] {
        if (staged) return s.request("POST", "/api/games/import", {{"games", json::array({*stage})}});
        return s.catalog({{"action", "confirm-import"}, {"id", "steam"}, {"revision", discovery.body.at("revision")},
                          {"record_id", record.at("record_id")}, {"review", record.at("review")}});
      };
      const auto grants = bytes(sidecar);
      ASSERT_FALSE(grants.empty());
      // A refresh on refusal would replace this distinct, active in-memory Library.
      proc::ctx_t sentinel {};
      sentinel.id = "1";
      sentinel.name = "Publication before save";
      sentinel.uuid = selected_uuid;
      proc::proc.reload_configuration(proc::proc_t {proc::proc.get_env(), {sentinel}});
      const auto readonly = fs::perms::owner_read | fs::perms::group_read;
      fs::permissions(target, readonly);
      const auto readonly_mode = fs::status(apps).permissions();
#ifndef _WIN32
      struct stat original {};
      ASSERT_EQ(::stat(apps.c_str(), &original), 0);
#endif
      const auto refused = confirm();
      EXPECT_EQ(refused.code, 400) << refused.body;
      EXPECT_FALSE(refused.body.value("status", true));
      const auto reason = refused.body.value("error", std::string {});
      EXPECT_EQ(reason, "The imported games could not be saved: " + file_handler::unwritable_file_reason(apps));
      EXPECT_NE(reason.find(linked ? "link to the read-only file " + fs::canonical(target).string() : "chmod u+w"), std::string::npos);
      check_location();
      EXPECT_EQ(bytes(apps), before);
      EXPECT_EQ(fs::status(apps).permissions(), readonly_mode);
      EXPECT_EQ(bytes(sidecar), grants);
      const auto held = proc::proc.get_apps();
      ASSERT_EQ(held.size(), 1u);
      EXPECT_EQ(held.front().name, sentinel.name);
      // Only the fixture owner changes the permission, before repeating the same reviewed action.
      fs::permissions(target, readonly | fs::perms::owner_write);
#ifndef _WIN32
      if (linked) {
        const auto parent = target.parent_path();
        const auto original_mode = fs::status(parent).permissions();
        auto restore_directory = util::fail_guard([&] { fs::permissions(parent, original_mode); });
        fs::permissions(parent, fs::perms::owner_read | fs::perms::owner_exec);
        if (::access(parent.c_str(), W_OK) != 0) {
          const auto failed = confirm();
          EXPECT_EQ(failed.code, 400);
          EXPECT_EQ(failed.body.value("error", std::string {}), "The imported games could not be saved.");
          EXPECT_EQ(bytes(target), before);
          EXPECT_EQ(bytes(sidecar), grants);
          const auto still_held = proc::proc.get_apps();
          ASSERT_EQ(still_held.size(), 1u);
          EXPECT_EQ(still_held.front().name, sentinel.name);
          check_location();
        }
      }
#endif
      const auto writable_mode = fs::status(apps).permissions();
      const auto saved = confirm();
      ASSERT_EQ(saved.code, 200) << saved.body;
      const auto entries = json::parse(bytes(apps)).at("apps");
      ASSERT_EQ(entries.size(), initial_rows.size() + 1);
      for (std::size_t i = 0; i < initial_rows.size(); ++i) {
        for (const auto &[field, value] : initial_rows.at(i).items()) {
          EXPECT_EQ(entries.at(i).at(field), value) << field;
        }
      }
      const auto &added = entries.back();
      EXPECT_EQ(added.at("uuid"), staged ? saved.body.at("imported_games").at(0).at("uuid") : saved.body.at("uuid"));
      EXPECT_EQ(added.at("catalog-source-id"), "steam");
      EXPECT_EQ(added.at("catalog-record-id"), record.at("record_id"));
      EXPECT_EQ(added.at("name"), record.at("title"));
      EXPECT_EQ(added.at("steam-appid"), stage->at("appid"));
      EXPECT_NE(added.at("detached").at(0).get<std::string>().find("steam://rungameid/"), std::string::npos);
      ASSERT_EQ(added.at("prep-cmd").size(), 1u);
      EXPECT_EQ(added.at("prep-cmd").at(0).at("undo"), proc::canonical_steam_shutdown_undo());
      EXPECT_EQ(fs::status(apps).permissions(), writable_mode);
#ifndef _WIN32
      struct stat committed {};
      ASSERT_EQ(::stat(apps.c_str(), &committed), 0);
      EXPECT_EQ(committed.st_uid, original.st_uid);
      EXPECT_EQ(committed.st_gid, original.st_gid);
#endif
      EXPECT_EQ(bytes(sidecar), grants);
      check_location();
    });
  }

  std::string import_case_name(const ::testing::TestParamInfo<std::tuple<bool, bool>> &info) {
    const auto [staged, linked] = info.param;
    return std::string(staged ? "Staged" : "Marketplace") + (linked ? "Linked" : "Regular");
  }

#ifdef _WIN32
  const auto file_locations = ::testing::Values(false);
#else
  const auto file_locations = ::testing::Bool();
#endif
  INSTANTIATE_TEST_SUITE_P(GrantedSteam, ReviewedImportRoutes, ::testing::Combine(::testing::Bool(), file_locations), import_case_name);
}  // namespace
