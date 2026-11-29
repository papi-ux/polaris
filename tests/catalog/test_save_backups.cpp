// Game Save Backups (API 11): package gates, saved decisions, fixed Ludusavi argument lists, and an
// end-to-end run against a real Ludusavi when LUDUSAVI_TEST_EXE names a verified binary. Every run
// uses a disposable home; nothing outside the test's temporary root is read or written.
#include "library_catalog_api.h"
#include "library_catalog_save_backups.h"

#include <gtest/gtest.h>
#include <fstream>
#include <future>
#include <thread>

#ifdef __linux__
namespace {
  namespace cat = library_catalog;
  namespace sb = library_catalog::save_backups;
  namespace fs = std::filesystem;
  using json = nlohmann::json;

  const std::string quest = "11111111-2222-4333-8444-555555555555";
  const std::string adjacent = "22222222-2222-4333-8444-555555555555";
  const std::string unknown = "33333333-2222-4333-8444-555555555555";
  const json tool_package = {{"api", 11}, {"id", "game-save-backups"}, {"kind", "tool"}, {"name", "Game Save Backups"},
                             {"publisher", "Polaris"}, {"version", "1.0.0"}, {"tool", "ludusavi-save-backups"},
                             {"permissions", {"preview-selected-game-saves", "back-up-to-chosen-folder", "restore-confirmed-backup"}}};

  void write_text(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
  }

  std::string read_text(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  std::string encode(const std::string &bytes) {
    std::string result(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int size = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(result.data()),
      reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()));
    result.resize(size);
    return result;
  }

  std::map<std::string, std::string> snapshot(const fs::path &root) {
    std::map<std::string, std::string> files;
    if (!fs::exists(root)) return files;
    for (const auto &entry : fs::recursive_directory_iterator(root))
      if (entry.is_regular_file()) files[fs::relative(entry.path(), root).string()] = read_text(entry.path());
    return files;
  }

  class SaveBackups : public testing::Test {
  protected:
    fs::path root, apps, home, appdata;
    std::unique_ptr<cat::registry> registry;
    std::string running;

    void SetUp() override {
      unsigned char nonce[8];
      ASSERT_EQ(RAND_bytes(nonce, sizeof(nonce)), 1);
      root = fs::temp_directory_path() / ("polaris-save-backups-" + cat::hex(nonce, sizeof(nonce)));
      home = root / "home";
      appdata = home / ".config/polaris";
      fs::create_directories(appdata);
      apps = appdata / "apps.json";
      write_text(apps, json{{"apps", json::array({
        {{"uuid", quest}, {"name", "My Quest (player title)"}, {"cmd", "quest"}, {"steam-appid", "990001"}, {"source", "steam"}},
        {{"uuid", adjacent}, {"name", "Adjacent Saga"}, {"cmd", "adjacent"}},
        {{"uuid", unknown}, {"name", "Unknown Saga"}, {"cmd", "unknown"}}})}}.dump());
      registry = std::make_unique<cat::registry>(apps, fs::path(CATALOG_ASSETS));
    }

    void TearDown() override {
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    json request(const json &body) {
      return cat::request(*registry, body, appdata, [&] { return json::parse(read_text(apps)).at("apps"); },
        [](const std::string &) -> std::optional<cat::library_entry> { return {}; }, [&] { return std::vector<fs::path>{home}; });
    }

    uint64_t revision() const { return registry->snapshot()->revision; }

    void install(const json &data, bool grant = true) {
      json review = {{"action", "inspect"}, {"file", encode(data.dump())}, {"pin", cat::digest(data.dump())}};
      const auto info = request(review).at("candidate");
      request({{"action", "install"}, {"file", encode(data.dump())}, {"pin", cat::digest(data.dump())}, {"id", info.at("id")},
               {"confirmed", info.at("digest")}, {"grant", false}, {"revision", revision()}});
      if (grant) request({{"action", "grant"}, {"id", info.at("id")}, {"revision", revision()}});
    }

    sb::context_t context(const std::string &uuid, std::string exe = {}) {
      sb::context_t ctx;
      ctx.paths = {home, appdata};
      ctx.ludusavi.exe = std::move(exe);
      ctx.getenv = [](const char *) -> const char * { return nullptr; };
      ctx.running_uuid = [this] { return running; };
      for (const auto &row : json::parse(read_text(apps)).at("apps"))
        if (row.at("uuid") == uuid) {
          ctx.game = sb::game_from_row(row);
          ctx.has_game = true;
        }
      return ctx;
    }

    json handle(json body, const sb::context_t &ctx) {
      if (!body.contains("revision")) body["revision"] = revision();
      if (!body.contains("uuid") && ctx.has_game) body["uuid"] = ctx.game.uuid;
      return sb::handle(*registry, body, ctx);
    }
  };

  TEST_F(SaveBackups, PackageAcceptsOnlyTheFixedHostTool) {
    for (const auto &[key, value] : std::vector<std::pair<std::string, json>> {
           {"command", "ludusavi"}, {"tool", "run"}, {"permissions", json::array({"back-up-every-game"})}, {"id", "other"},
           {"path", "/usr/bin/ludusavi"}, {"kind", "source"}}) {
      auto changed = tool_package;
      changed[key] = value;
      EXPECT_THROW(install(changed), std::exception) << key;
    }
    install(tool_package, false);
    const auto *tool = sb::tool(*registry->snapshot());
    ASSERT_NE(tool, nullptr);
    EXPECT_TRUE(tool->info.at("compatible").get<bool>());
    EXPECT_FALSE(tool->active());
    EXPECT_NE(tool->info.at("access").get<std::string>().find("never installs Ludusavi"), std::string::npos);
    EXPECT_GE(cat::host_api, 11);
  }

  TEST_F(SaveBackups, DecisionsPersistPauseWithAccessAndClearOnUninstall) {
    install(tool_package);
    const auto ctx = context(quest);
    fs::create_directories(home / "Backups");
    const auto saved = handle({{"action", "save-backups-destination"}, {"path", "~/Backups/Games"}, {"keep", 3}}, ctx);
    EXPECT_EQ(saved.at("destination"), (home / "Backups/Games").string());
    EXPECT_EQ(saved.at("keep"), 3);
    // A stale revision is refused, and nothing changes.
    EXPECT_THROW(handle({{"action", "save-backups-destination"}, {"path", "~/Elsewhere"}, {"revision", 1}}, ctx), std::exception);
    registry = std::make_unique<cat::registry>(apps, fs::path(CATALOG_ASSETS));
    EXPECT_EQ(sb::decisions(*sb::tool(*registry->snapshot())).at("destination"), (home / "Backups/Games").string());
    request({{"action", "revoke"}, {"id", "game-save-backups"}, {"revision", revision()}});
    EXPECT_THROW(handle({{"action", "save-backups-destination"}, {"path", "~/Backups/Other"}}, ctx), std::exception);
    EXPECT_EQ(handle({{"action", "save-backups-status"}}, ctx).at("state"), "access-off");
    request({{"action", "grant"}, {"id", "game-save-backups"}, {"revision", revision()}});
    EXPECT_EQ(sb::decisions(*sb::tool(*registry->snapshot())).at("keep"), 3);
    request({{"action", "remove"}, {"id", "game-save-backups"}, {"revision", revision()}});
    install(tool_package);
    EXPECT_FALSE(sb::decisions(*sb::tool(*registry->snapshot())).contains("destination"));
    EXPECT_EQ(json::parse(read_text(apps)).at("apps").size(), 3u);
  }

  TEST_F(SaveBackups, SavedToolStateIsValidatedOnLoad) {
    EXPECT_TRUE(cat::valid_tool_state("ludusavi-save-backups", json{{"destination", "/tmp/fixture-player/Backups"}, {"keep", 5}, {"titles", {{quest, "Title"}}}}));
    EXPECT_FALSE(cat::valid_tool_state("ludusavi-save-backups", json{{"destination", "relative"}}));
    EXPECT_FALSE(cat::valid_tool_state("ludusavi-save-backups", json{{"keep", 0}}));
    EXPECT_FALSE(cat::valid_tool_state("ludusavi-save-backups", json{{"titles", {{"not-a-uuid", "Title"}}}}));
    EXPECT_FALSE(cat::valid_tool_state("ludusavi-save-backups", json{{"command", "rm"}}));
    EXPECT_FALSE(cat::valid_tool_state("per-game-mangohud", json::object()));
  }

  TEST_F(SaveBackups, DestinationStaysInHomeOrMountedDrivesAndOutOfPolaris) {
    const sb::paths_t paths {home, appdata};
    fs::create_directories(home / "Games");
    EXPECT_EQ(sb::normalize_destination("~/Games/Saves", paths), (home / "Games/Saves").string());
    EXPECT_EQ(sb::normalize_destination(" " + (home / "Games/Saves/").string() + " ", paths), (home / "Games/Saves").string());
    for (const auto &bad : {std::string("Games"), std::string("~/../outside"), std::string("/etc/backups"), std::string("~"),
                            (appdata / "saves").string(), home.string(), std::string(""), std::string("~/a\nb")})
      EXPECT_THROW(sb::normalize_destination(bad, paths), std::invalid_argument) << bad;
    fs::create_directories(root / "outside");
    fs::create_directory_symlink(root / "outside", home / "escape");
    EXPECT_THROW(sb::normalize_destination("~/escape/saves", paths), std::invalid_argument);
  }

  TEST_F(SaveBackups, LudusaviArgumentsAreFixedAndEndWithTheOneTitle) {
    const sb::paths_t paths {home, appdata};
    const sb::ludusavi_t l {"/opt/ludusavi"};
    const auto config = (appdata / "game-save-backups/ludusavi").string();
    EXPECT_EQ(sb::backup_argv(l, paths, "/tmp/fixture-player/B", "-Dash Title", true, 4),
              (std::vector<std::string>{"/opt/ludusavi", "--config", config, "--no-manifest-update", "backup", "--api", "--preview",
                                        "--no-cloud-sync", "--path", "/tmp/fixture-player/B", "--", "-Dash Title"}));
    EXPECT_EQ(sb::backup_argv(l, paths, "/tmp/fixture-player/B", "T", false, 4),
              (std::vector<std::string>{"/opt/ludusavi", "--config", config, "--no-manifest-update", "backup", "--api", "--force",
                                        "--no-cloud-sync", "--path", "/tmp/fixture-player/B", "--format", "simple", "--full-limit", "4",
                                        "--differential-limit", "0", "--", "T"}));
    EXPECT_EQ(sb::restore_argv(l, paths, "/tmp/fixture-player/B", "T", "backup-20261123T105127Z", false),
              (std::vector<std::string>{"/opt/ludusavi", "--config", config, "--no-manifest-update", "restore", "--api", "--force",
                                        "--no-cloud-sync", "--path", "/tmp/fixture-player/B", "--backup", "backup-20261123T105127Z", "--", "T"}));
    EXPECT_EQ(sb::list_argv(l, paths, "/tmp/fixture-player/B", "T"),
              (std::vector<std::string>{"/opt/ludusavi", "--config", config, "--no-manifest-update", "backups", "--api", "--path",
                                        "/tmp/fixture-player/B", "--", "T"}));
    sb::game_t game {quest, "My Quest", "steam", "990001", "my-quest", "1207658924"};
    EXPECT_EQ(sb::find_argv(l, paths, game),
              (std::vector<std::string>{"/opt/ludusavi", "--config", config, "--no-manifest-update", "find", "--api", "--multiple",
                                        "--normalized", "--steam-id", "990001", "--gog-id", "1207658924", "--lutris-id", "my-quest",
                                        "--", "My Quest"}));
    for (const auto &argv : {sb::backup_argv(l, paths, "/d", "T", true, 1), sb::restore_argv(l, paths, "/d", "T", "b", true)}) {
      EXPECT_EQ(std::count(argv.begin(), argv.end(), "--cloud-sync"), 0);
      EXPECT_EQ(std::count(argv.begin(), argv.end(), "wrap"), 0);
    }
    EXPECT_THROW(sb::valid_backup_name("--force"), std::invalid_argument);
    EXPECT_THROW(sb::valid_title(""), std::invalid_argument);
    const auto env = sb::child_environment(paths, [](const char *key) -> const char * {
      return std::string_view(key) == "XDG_DATA_HOME" ? "/tmp/fixture-player/.local/share" : nullptr;
    });
    EXPECT_EQ(env, (std::vector<std::string>{"HOME=" + home.string(), "PATH=/usr/local/bin:/usr/bin:/bin", "LANG=C.UTF-8",
                                             "XDG_DATA_HOME=/tmp/fixture-player/.local/share"}));
    const auto yaml = sb::config_yaml("/tmp/fixture-player/B", 4, json::array({{{"store", "steam"}, {"path", "/tmp/fixture-player/.steam/steam"}}}));
    for (const auto *expected : {"synchronize: false", "check: false", "full: 4", "differential: 0", "customGames: []",
                                 "store: steam", "path: \"/tmp/fixture-player/B\""})
      EXPECT_NE(yaml.find(expected), std::string::npos) << expected;
  }

  TEST_F(SaveBackups, ReadsLudusaviAnswersAndBindsReviews) {
    const json preview = json::parse(R"({"overall":{"totalGames":1},"games":{"Fixture Quest":{"decision":"Processed","change":"New",
      "files":{"/h/.local/share/q/slot1.sav":{"change":"New","bytes":9},"/h/.local/share/q/settings.ini":{"change":"Same","bytes":9,
      "failed":true,"error":{"message":"denied"}}},"registry":{}}}})");
    const auto files = sb::files_for(preview, "Fixture Quest", "/h");
    EXPECT_EQ(files.at("count"), 2);
    EXPECT_EQ(files.at("bytes"), 18);
    EXPECT_EQ(files.at("failed"), 1);
    EXPECT_EQ(files.at("change"), "New");
    EXPECT_EQ(files.at("files").at(0).at("path"), "~/.local/share/q/settings.ini");
    EXPECT_EQ(files.at("files").at(0).at("error"), "denied");
    EXPECT_EQ(sb::files_for(preview, "Other", "/h").at("count"), 0);
    const json listing = json::parse(R"({"games":{"Fixture Quest":{"backupPath":"/b","backups":[
      {"name":"backup-1","when":"2026-11-23T10:51:27.5Z","os":"linux","locked":false},
      {"name":"backup-2","when":"2026-11-23T10:52:27.5Z","os":"linux","locked":false}]}}})");
    const auto list = sb::backups_for(listing, "Fixture Quest");
    ASSERT_EQ(list.size(), 2u);
    EXPECT_EQ(list.at(0).at("name"), "backup-2");
    const auto a = sb::review_token(7, quest, "T", "/b", "", files);
    EXPECT_NE(a, sb::review_token(8, quest, "T", "/b", "", files));
    EXPECT_NE(a, sb::review_token(7, quest, "T", "/c", "", files));
    EXPECT_NE(a, sb::review_token(7, quest, "T", "/b", "backup-1", files));
    EXPECT_TRUE(sb::unknown_title(json::parse(R"({"errors":{"unknownGames":["T"]},"games":{}})"), "T"));
  }

  TEST_F(SaveBackups, MissingLudusaviIsAStateNotAnError) {
    install(tool_package);
    auto ctx = context(quest);
    const auto status = handle({{"action", "save-backups-status"}}, ctx);
    EXPECT_EQ(status.at("state"), "ludusavi-missing");
    EXPECT_EQ(status.at("game").at("name"), "My Quest (player title)");
    EXPECT_FALSE(status.at("game").at("running").get<bool>());
    EXPECT_THROW(handle({{"action", "save-backups-preview"}}, ctx), std::invalid_argument);
    ctx.ludusavi.flatpak = true;
    EXPECT_EQ(handle({{"action", "save-backups-status"}}, ctx).at("state"), "ludusavi-flatpak");
    EXPECT_FALSE(fs::exists(appdata / "game-save-backups"));
  }

  // ---------------------------------------------------------------------------------------------
  // Real Ludusavi, disposable home

  class RealLudusavi : public SaveBackups {
  protected:
    std::string exe;
    fs::path quest_saves, adjacent_saves;

    void SetUp() override {
      const char *configured = std::getenv("LUDUSAVI_TEST_EXE");
      if (!configured || !*configured) GTEST_SKIP() << "LUDUSAVI_TEST_EXE names no verified Ludusavi binary";
      SaveBackups::SetUp();
      exe = fs::canonical(configured).string();
      quest_saves = home / ".local/share/fixture-quest/saves";
      adjacent_saves = home / ".local/share/adjacent-saga";
      write_text(quest_saves / "slot1.sav", "quest v1\n");
      write_text(quest_saves / "settings.ini", "volume=5\n");
      write_text(adjacent_saves / "profile.dat", "adjacent v1\n");
      // The player's own Ludusavi data, which Polaris copies only when asked.
      write_text(home / ".config/ludusavi/manifest.yaml",
        "Fixture Quest:\n  files:\n    <home>/.local/share/fixture-quest/saves:\n      when:\n        - os: linux\n"
        "  steam:\n    id: 990001\n"
        "Adjacent Saga:\n  files:\n    <home>/.local/share/adjacent-saga:\n      when:\n        - os: linux\n");
      install(tool_package);
    }
  };

  TEST_F(RealLudusavi, PreviewBackUpChangeAndRestoreOneChosenVersion) {
    auto ctx = context(quest, exe);
    auto status = handle({{"action", "save-backups-status"}}, ctx);
    EXPECT_EQ(status.at("state"), "data-missing");
    EXPECT_EQ(status.at("ludusavi").at("version"), "0.31.0");
    EXPECT_TRUE(status.at("data").at("installed_copy").get<bool>());
    // Download Save Locations is the one networked step, so the test never runs it unless the caller
    // says the test has no network (LUDUSAVI_TEST_OFFLINE=1): there it must fail and say so.
    if (const char *offline = std::getenv("LUDUSAVI_TEST_OFFLINE"); offline && std::string_view(offline) == "1") {
      EXPECT_THROW(handle({{"action", "save-backups-data"}, {"source", "download"}}, ctx), std::invalid_argument);
      EXPECT_FALSE(fs::exists(appdata / "game-save-backups/ludusavi/manifest.yaml"));
    }
    handle({{"action", "save-backups-data"}, {"source", "installed"}}, ctx);
    EXPECT_EQ(handle({{"action", "save-backups-status"}}, ctx).at("state"), "destination-missing");
    const auto destination = home / "Game Save Backups";
    fs::create_directories(home);
    handle({{"action", "save-backups-destination"}, {"path", "~/Game Save Backups"}, {"keep", 5}}, ctx);
    EXPECT_EQ(handle({{"action", "save-backups-status"}}, ctx).at("state"), "title-missing");

    // The saved title differs from Ludusavi's; the Steam ID finds it, and the player confirms it.
    const auto found = handle({{"action", "save-backups-find"}}, ctx);
    ASSERT_FALSE(found.at("candidates").empty());
    EXPECT_EQ(found.at("candidates").at(0).at("title"), "Fixture Quest");
    EXPECT_THROW(handle({{"action", "save-backups-title"}, {"title", "Not In The Data"}}, ctx), std::invalid_argument);
    handle({{"action", "save-backups-title"}, {"title", "Fixture Quest"}}, ctx);
    EXPECT_EQ(handle({{"action", "save-backups-status"}}, ctx).at("state"), "ready");

    const auto live_before = snapshot(home / ".local/share");
    auto preview = handle({{"action", "save-backups-preview"}}, ctx).at("preview");
    EXPECT_EQ(preview.at("count"), 2);
    EXPECT_EQ(preview.at("change"), "New");
    // Preview and cancel change nothing: no backup folder, identical saves.
    EXPECT_FALSE(fs::exists(destination));
    EXPECT_EQ(snapshot(home / ".local/share"), live_before);
    EXPECT_THROW(handle({{"action", "save-backups-backup"}, {"review", "not-the-review"}}, ctx), std::invalid_argument);
    EXPECT_FALSE(fs::exists(destination));

    running = quest;
    EXPECT_THROW(handle({{"action", "save-backups-backup"}, {"review", preview.at("review")}}, ctx), std::invalid_argument);
    EXPECT_FALSE(fs::exists(destination));
    running = adjacent;
    auto first = handle({{"action", "save-backups-backup"}, {"review", preview.at("review")}}, ctx);
    EXPECT_EQ(first.at("result"), "backed-up");
    ASSERT_EQ(first.at("backups").size(), 1u);
    const auto oldest = first.at("backups").at(0).at("name").get<std::string>();

    // Nothing changed: no new backup.
    preview = handle({{"action", "save-backups-preview"}}, ctx).at("preview");
    EXPECT_EQ(preview.at("change"), "Same");
    EXPECT_EQ(handle({{"action", "save-backups-backup"}, {"review", preview.at("review")}}, ctx).at("result"), "unchanged");

    write_text(quest_saves / "slot1.sav", "quest v2\n");
    write_text(quest_saves / "slot2.sav", "new slot\n");
    preview = handle({{"action", "save-backups-preview"}}, ctx).at("preview");
    EXPECT_EQ(preview.at("change"), "Different");
    const auto second = handle({{"action", "save-backups-backup"}, {"review", preview.at("review")}}, ctx);
    ASSERT_EQ(second.at("backups").size(), 2u);
    EXPECT_NE(second.at("backups").at(0).at("name"), oldest);

    // The player keeps playing; then restores the first version on purpose.
    write_text(quest_saves / "slot1.sav", "quest v3 (live)\n");
    const auto before_restore = snapshot(home / ".local/share");
    const auto restore = handle({{"action", "save-backups-restore-preview"}, {"backup", oldest}}, ctx).at("preview");
    EXPECT_EQ(restore.at("change"), "Different");
    EXPECT_EQ(snapshot(home / ".local/share"), before_restore);
    EXPECT_THROW(handle({{"action", "save-backups-restore"}, {"backup", oldest}, {"review", "stale"}}, ctx), std::invalid_argument);
    EXPECT_THROW(handle({{"action", "save-backups-restore"}, {"backup", "backup-19990101T000000Z"}, {"review", restore.at("review")}}, ctx),
                 std::invalid_argument);
    running = quest;
    EXPECT_THROW(handle({{"action", "save-backups-restore"}, {"backup", oldest}, {"review", restore.at("review")}}, ctx), std::invalid_argument);
    EXPECT_EQ(snapshot(home / ".local/share"), before_restore);
    running.clear();
    const auto restored = handle({{"action", "save-backups-restore"}, {"backup", oldest}, {"review", restore.at("review")}}, ctx);
    EXPECT_EQ(restored.at("result"), "restored");
    EXPECT_EQ(read_text(quest_saves / "slot1.sav"), "quest v1\n");
    EXPECT_EQ(read_text(quest_saves / "settings.ini"), "volume=5\n");
    // Restore replaces files from the backup; a file the backup never had stays.
    EXPECT_EQ(read_text(quest_saves / "slot2.sav"), "new slot\n");
    EXPECT_EQ(read_text(adjacent_saves / "profile.dat"), "adjacent v1\n");
    std::vector<std::string> games;
    for (const auto &entry : fs::directory_iterator(destination)) games.push_back(entry.path().filename().string());
    EXPECT_EQ(games, std::vector<std::string> {"Fixture Quest"});

    // A different folder lists only its own backups; the old ones stay where they were.
    handle({{"action", "save-backups-destination"}, {"path", "~/Second Folder"}}, ctx);
    EXPECT_TRUE(handle({{"action", "save-backups-list"}}, ctx).at("backups").empty());
    EXPECT_TRUE(fs::exists(destination / "Fixture Quest"));

    // Revoking access stops every step at once.
    request({{"action", "revoke"}, {"id", "game-save-backups"}, {"revision", revision()}});
    EXPECT_THROW(handle({{"action", "save-backups-list"}}, ctx), std::invalid_argument);
  }

  TEST_F(RealLudusavi, UnknownTitlesAndABusyHostAreStates) {
    auto ctx = context(unknown, exe);
    handle({{"action", "save-backups-data"}, {"source", "installed"}}, ctx);
    handle({{"action", "save-backups-destination"}, {"path", "~/Backups"}}, ctx);
    EXPECT_TRUE(handle({{"action", "save-backups-find"}}, ctx).at("candidates").empty());
    EXPECT_THROW(handle({{"action", "save-backups-preview"}}, ctx), std::invalid_argument);
    // Another request holds the one operation lock on its own thread.
    std::promise<void> locked, release;
    std::thread holder([&] {
      std::unique_lock held(sb::operation_mutex());
      locked.set_value();
      release.get_future().wait();
    });
    locked.get_future().wait();
    EXPECT_TRUE(handle({{"action", "save-backups-status"}}, ctx).at("busy").get<bool>());
    try {
      handle({{"action", "save-backups-find"}}, ctx);
      ADD_FAILURE() << "a second operation must be refused";
    } catch (const std::invalid_argument &e) {
      EXPECT_NE(std::string(e.what()).find("Another save backup"), std::string::npos);
    }
    release.set_value();
    holder.join();
  }
}  // namespace
#endif
