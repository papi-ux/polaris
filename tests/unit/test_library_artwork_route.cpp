/**
 * @file tests/unit/test_library_artwork_route.cpp
 * @brief The console's authenticated Library artwork reads, local selections and cache behavior.
 */
#include "../tests_common.h"

#include <Simple-Web-Server/client_https.hpp>
#include <src/config.h>
#include <src/confighttp.h>
#include <src/crypto.h>
#include <src/game_artwork.h>
#include <src/game_artwork_override.h>
#include <src/game_artwork_provider.h>
#include <src/library_catalog.h>
#include <src/library_catalog_artwork.h>
#include <src/library_catalog_posters.h>
#include <src/process.h>
#include <src/utility.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {
  namespace fs = std::filesystem;
  using reply_t = game_artwork::providers::transport_response_t;
  using provider_request_t = game_artwork::providers::request_t;
  using provider_t = std::function<std::optional<reply_t>(const provider_request_t &)>;

  constexpr auto GAME_UUID = "4C1B7E2A-9F0D-4E55-8A31-6B2F0C9D1E77";  // a Steam title
  constexpr auto OFF_UUID = "7D3E0B6C-2A41-4F88-9C15-0E6A5B4D3C21";  // a Steam title after Remove artwork
  constexpr auto DESKTOP_UUID = "A0B1C2D3-E4F5-4A6B-8C7D-8E9F0A1B2C3D";  // mirrors the desktop
  constexpr auto LOCAL_UUID = "5E6F7A8B-9C0D-4E1F-A2B3-C4D5E6F7A8B9";  // a game without a Steam app id
  constexpr auto UNKNOWN_UUID = "0F1E2D3C-4B5A-4968-8776-655443322110";
  constexpr auto STEAM_APPID = "620";
  constexpr auto STEAM_ROOT = "https://cdn.cloudflare.steamstatic.com/steam/apps/620/";

  const std::vector<unsigned char> JPEG {0xff, 0xd8, 0xff, 0xe0, 'h', 'e', 'r', 'o'};
  const std::vector<unsigned char> PNG {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 'l', 'o', 'g', 'o'};

  std::string text(const std::vector<unsigned char> &bytes) {
    return {bytes.begin(), bytes.end()};
  }

  void write_bytes(const fs::path &path, const std::vector<unsigned char> &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }

  fs::path cached(const fs::path &appdata, const char *uuid, const char *file) {
    return game_artwork::cache_root(appdata) / uuid / file;
  }

  struct http_reply_t {
    int code = 0;
    std::string body;
    SimpleWeb::CaseInsensitiveMultimap header;

    std::string value(const std::string &name) const {
      const auto found = header.find(name);
      return found == header.end() ? std::string {} : found->second;
    }
  };

  struct library_artwork_route: testing::Test {
    void SetUp() override {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      directory = fs::temp_directory_path() / ("polaris-library-artwork-" + std::to_string(nonce));
      appdata = directory / "appdata";
      fs::create_directories(appdata);
      old_config = config::sunshine;
      old_apps_file = config::stream.file_apps;
      old_steamgriddb_key = config::steamgriddb_api_key();
      old_catalog.emplace(proc::proc.get_env(), proc::proc.get_apps());
      config::sunshine.username = "artwork-fixture-user";
      config::sunshine.api_key = "artwork-fixture-key";
      config::sunshine.config_file = (directory / "polaris.conf").string();
      // A fill must not use it: the console never reaches SteamGridDB.
      config::set_steamgriddb_api_key("mock-only-key");
      config::stream.file_apps = (directory / "apps.json").string();
      const nlohmann::json apps {
        {"version", 15},
        {"apps", nlohmann::json::array({
          {{"uuid", GAME_UUID}, {"name", "Portal"}, {"cmd", "/usr/bin/true"}, {"steam-appid", STEAM_APPID}},
          {{"uuid", OFF_UUID}, {"name", "Portal 2"}, {"cmd", "/usr/bin/true"}, {"steam-appid", "640"}},
          {{"uuid", DESKTOP_UUID}, {"name", "My Desktop"}, {"cmd", "/usr/bin/true"}, {"steam-appid", "660"}, {"desktop-mirror", true}},
          {{"uuid", LOCAL_UUID}, {"name", "Homebrew"}, {"cmd", "/usr/bin/true"}},
        })},
      };
      std::ofstream(config::stream.file_apps) << apps.dump();
      proc::refresh(config::stream.file_apps, false);

      confighttp::set_library_artwork_for_tests([this](const provider_request_t &request, std::uintmax_t) -> std::optional<reply_t> {
        provider_t provider;
        {
          std::lock_guard lock(mutex);
          requests.push_back(request);
          provider = this->provider;
        }
        return provider ? provider(request) : std::nullopt;
      }, appdata);

      const auto credentials = crypto::gen_creds("localhost", 2048);
      const auto cert = directory / "cert.pem", key = directory / "key.pem";
      std::ofstream(cert) << credentials.x509;
      std::ofstream(key) << credentials.pkey;
      fs::permissions(key, fs::perms::owner_read | fs::perms::owner_write);
      server = std::async(std::launch::async, [&, cert, key]() {
        try {
          confighttp::run_library_artwork_routes_for_tests(cert.string(), key.string(),
            [&](unsigned short port, std::function<void()> stop) {
              stop_server = std::move(stop);
              listening.set_value(port);
            });
        } catch (...) {
          if (!stop_server) listening.set_exception(std::current_exception());
          else throw;
        }
      });
      port = listening.get_future().get();
    }

    void TearDown() override {
      if (stop_server) stop_server();
      if (server.valid()) server.get();
      confighttp::set_library_artwork_for_tests({}, std::nullopt);
      confighttp::forget_library_artwork_fills_for_tests();
      config::set_steamgriddb_api_key(old_steamgriddb_key);
      config::sunshine = old_config;
      config::stream.file_apps = old_apps_file;
      // Reload only the copied model; do not invoke refresh's process termination default.
      if (old_catalog) proc::proc.reload_configuration(std::move(*old_catalog));
      std::error_code ignored;
      fs::remove_all(directory, ignored);
    }

    http_reply_t get(const std::string &path, const std::string &token = "artwork-fixture-key",
                     const std::string &if_none_match = {}) const {
      SimpleWeb::Client<SimpleWeb::HTTPS> client {"127.0.0.1:" + std::to_string(port), false};
      client.config.timeout = 2;
      client.config.timeout_connect = 2;
      SimpleWeb::CaseInsensitiveMultimap headers;
      if (!token.empty()) headers.emplace("Authorization", "Bearer " + token);
      if (!if_none_match.empty()) headers.emplace("If-None-Match", if_none_match);
      const auto response = client.request("GET", path, "", headers);
      return {std::stoi(response->status_code.substr(0, 3)), response->content.string(), response->header};
    }

    static std::string artwork(const char *uuid, const char *kind) {
      return std::string("/api/apps/") + uuid + "/artwork/" + kind;
    }

    std::vector<provider_request_t> seen() {
      std::lock_guard lock(mutex);
      return requests;
    }

    void set_provider(provider_t value) {
      std::lock_guard lock(mutex);
      provider = std::move(value);
    }

    void expect_miss(const http_reply_t &reply) {
      EXPECT_EQ(reply.code, 404);
      EXPECT_EQ(reply.body, "No artwork");
      EXPECT_EQ(reply.value("Content-Type"), "text/plain");
      EXPECT_EQ(reply.value("Cache-Control"), "no-store");
      EXPECT_EQ(reply.value("X-Content-Type-Options"), "nosniff");
      EXPECT_FALSE(reply.value("Content-Security-Policy").empty());
    }

    fs::path directory, appdata;
    config::sunshine_t old_config;
    std::string old_apps_file, old_steamgriddb_key;
    std::optional<proc::proc_t> old_catalog;
    std::mutex mutex;
    std::vector<provider_request_t> requests;
    provider_t provider;
    std::promise<unsigned short> listening;
    std::function<void()> stop_server;
    std::future<void> server;
    unsigned short port = 0;
  };
}  // namespace

TEST_F(library_artwork_route, MissingPostersMatchCurrentReadsWithoutFetching) {
  write_bytes(cached(appdata, GAME_UUID, "poster.override.png"), PNG);
  write_bytes(cached(appdata, LOCAL_UUID, "hero.override.jpg"), JPEG);
  write_bytes(cached(appdata, DESKTOP_UUID, "poster.steamgriddb.png"), PNG);
  const auto listing = get("/api/apps");
  ASSERT_EQ(listing.code, 200);
  const auto missing = nlohmann::json::parse(listing.body).at("artwork_missing_poster");
  for (const auto uuid : {GAME_UUID, OFF_UUID, DESKTOP_UUID, LOCAL_UUID}) {
    const auto code = get(artwork(uuid, "poster") + "?media=current").code;
    ASSERT_TRUE(code == 200 || code == 404) << uuid;
    EXPECT_EQ(std::find(missing.begin(), missing.end(), uuid) != missing.end(), code == 404) << uuid;
  }
  EXPECT_NE(std::find(missing.begin(), missing.end(), LOCAL_UUID), missing.end());
  EXPECT_EQ(std::find(missing.begin(), missing.end(), GAME_UUID), missing.end());
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, CuratedDesktopRetainsThePublishedIdsAndRefreshesTheStoredPoster) {
  namespace cat = library_catalog;
  const fs::path sources = fs::path(POLARIS_SOURCE_DIR) / "src_assets/common/assets";
  const fs::path test_assets = fs::path(POLARIS_TEST_BIN_DIR) / "assets";
  std::vector<fs::path> added;
  auto cleanup = util::fail_guard([&] {
    for (const auto &path : added) { std::error_code ignored; fs::remove(path, ignored); }
  });
  for (const char *file : {"desktop.png", "polaris-desktop.png"}) {
    if (fs::is_regular_file(proc::resolve_bundled_asset(file))) continue;
    fs::create_directories(test_assets);
    if (fs::copy_file(sources / file, test_assets / file, fs::copy_options::skip_existing)) added.push_back(test_assets / file);
  }
  const auto shipped = fs::path(proc::resolve_bundled_asset("desktop.png"));
  const auto curated = fs::path(proc::resolve_bundled_asset("polaris-desktop.png"));
  const auto hash_file = [](const fs::path &path) { return cat::digest(cat::read_bytes(path, game_artwork::maximum_asset_bytes)); };
  const auto original = hash_file(shipped);
  const auto replacement = hash_file(curated);
  ASSERT_EQ(original, "872fa4d8b0cf63f3cdb9e2b71537162340d327002ec6a56c24ef73bd93b2573e");
  ASSERT_NE(original, replacement);

  const auto sample = nlohmann::json::parse(std::ifstream(fs::path(POLARIS_SOURCE_DIR) / "src_assets/linux/assets/apps.json"));
  auto mirror = sample.at("apps").at(0);
  mirror["uuid"] = DESKTOP_UUID;
  auto namesake = mirror;
  namesake["uuid"] = GAME_UUID;
  namesake["cmd"] = "fixture-game";
  auto renamed = mirror;
  renamed["uuid"] = OFF_UUID;
  renamed["name"] = "My Workstation";
  renamed["source"] = "manual";
  renamed["env"] = {{"SHELF_LABEL", "myDesk"}};
  renamed["image-path"] = fs::absolute(shipped).string();
  auto custom = mirror;
  custom["uuid"] = LOCAL_UUID;
  custom["name"] = "My Marker";
  const auto chosen = directory / "desktop.png";
  fs::copy_file(sources / "heroic.png", chosen);
  custom["image-path"] = chosen.string();
  const std::string document = nlohmann::json{{"version",15},{"apps",{mirror,namesake,renamed,custom}}}.dump();
  std::ofstream(config::stream.file_apps) << document;
  config::sunshine.prep_cmds.emplace_back("fixture global setup", "", false);
  config::sunshine.state_cmds.emplace_back("", "fixture global resume", false);
  proc::refresh(config::stream.file_apps, false);

  const auto apps = proc::proc.get_apps();
  const auto published = [&](const char *uuid) {
    return std::find_if(apps.begin(), apps.end(), [&](const auto &app) { return app.uuid == uuid; });
  };
  const auto primary = published(DESKTOP_UUID), game = published(GAME_UUID);
  ASSERT_NE(primary, apps.end());
  ASSERT_NE(game, apps.end());
  EXPECT_EQ(primary->image_path, "desktop.png");
  EXPECT_EQ(primary->id, "745776319");
  EXPECT_EQ(game->id, "668061170");  // The original image, shared title and second row index.
  RecordProperty("desktop_app_id", primary->id);
  RecordProperty("namesake_app_id", game->id);

  // Simulate an upgrade from the actual local poster, including its recorded modification time.
  ASSERT_TRUE(game_artwork::cache_local_poster(appdata, DESKTOP_UUID, {shipped, game_artwork::source_e::local}));
  const auto cached_path = cached(appdata, DESKTOP_UUID, "poster.local.png");
  EXPECT_EQ(hash_file(cached_path), original);
  const auto listing = get("/api/apps");
  ASSERT_EQ(listing.code, 200);
  const auto data = nlohmann::json::parse(listing.body);
  const auto &missing = data.at("artwork_missing_poster");
  EXPECT_EQ(std::find(missing.begin(), missing.end(), DESKTOP_UUID), missing.end());
  const auto expected_listing = game_artwork::make_manifest(DESKTOP_UUID,
    {{game_artwork::kind_e::poster, game_artwork::source_e::local, curated, "image/png"}});
  EXPECT_EQ(data.at("artwork_revisions").at(DESKTOP_UUID), expected_listing.at("revision"));

  const auto image = [&](const char *uuid, bool current) {
    const auto reply = get(artwork(uuid, "poster") + (current ? "?media=current" : ""));
    EXPECT_EQ(reply.code, 200) << uuid;
    EXPECT_EQ(reply.value("Content-Type"), "image/png") << uuid;
    return cat::digest(reply.body);
  };
  const auto current = image(DESKTOP_UUID, true);
  RecordProperty("signed_in_current", current);
  EXPECT_EQ(current, replacement);
  EXPECT_EQ(hash_file(cached_path), original) << "A current read does not write the cache.";
  const auto stored = image(DESKTOP_UUID, false);
  RecordProperty("stored_role", stored);
  EXPECT_EQ(stored, replacement);
  EXPECT_EQ(hash_file(cached_path), replacement);
  EXPECT_EQ(image(GAME_UUID, true), original);
  EXPECT_EQ(image(OFF_UUID, true), replacement);
  const auto selected = hash_file(chosen);
  EXPECT_EQ(image(LOCAL_UUID, true), selected);

  fs::copy_file(chosen, cached(appdata, DESKTOP_UUID, "poster.override.png"));
  EXPECT_EQ(image(DESKTOP_UUID, true), selected);
  EXPECT_EQ(image(DESKTOP_UUID, false), selected);
  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(appdata, DESKTOP_UUID));
  EXPECT_FALSE(game_artwork::automatic_artwork_lookup_enabled(appdata, DESKTOP_UUID));
  EXPECT_EQ(image(DESKTOP_UUID, true), replacement);
  EXPECT_EQ(image(GAME_UUID, true), original);
  EXPECT_EQ(cat::read_bytes(config::stream.file_apps, cat::max_state), document);
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, CuratedDesktopDoesNotRelabelUtilitiesToolsOrAnOfflineCustomFile) {
  proc::ctx_t mirror {};
  mirror.uuid = DESKTOP_UUID;
  mirror.name = "Desktop";
  mirror.source = "manual";
  proc::set_launch_as(mirror, "desktop_display");
  mirror.image_path = "desktop.png";
  const auto unchanged = [](const proc::ctx_t &app) {
    SCOPED_TRACE(app.uuid + " / " + app.image_path);
    EXPECT_EQ(library_catalog::configured_artwork_image(app),
              library_catalog::configured_artwork_image(app.image_path, proc::uses_bundled_utility_artwork(app)));
  };
  for (const auto id : {FALLBACK_DESKTOP_UUID, VIRTUAL_DISPLAY_UUID, REMOTE_INPUT_UUID, TERMINATE_APP_UUID}) {
    auto utility = mirror;
    utility.uuid = id;
    unchanged(utility);
  }
  auto tool = mirror;
  tool.prep_cmds.emplace_back("fixture tool", "", false);
  unchanged(tool);
  tool = mirror;
  tool.state_cmds.emplace_back("", "fixture tool", false);
  unchanged(tool);
  tool = mirror;
  tool.detached.emplace_back("setsid steam -gamepadui");
  unchanged(tool);
  tool = mirror;
  tool.steam_appid = "620";
  unchanged(tool);
  tool = mirror;
  proc::set_launch_as(tool, "host_default");
  unchanged(tool);

  mirror.image_path = (directory / "unmounted" / "desktop.png").string();
  EXPECT_EQ(library_catalog::configured_artwork_image(mirror), fs::path(mirror.image_path));
  EXPECT_TRUE(library_catalog::local_artwork_candidates(mirror, appdata).empty());
  EXPECT_TRUE(seen().empty());
}

TEST(LibraryArtworkReadPath, UsesAbsolutePackageNamesAndPreservesParentTraversalForRejection) {
  const fs::path relative = fs::path(".") / "assets" / "desktop.png";
  const fs::path target = fs::current_path() / "assets" / "desktop.png";
  EXPECT_EQ(proc::artwork_read_path(relative), target);
  EXPECT_EQ(proc::artwork_read_path(target), target);
  const fs::path parent = fs::path("chosen") / ".." / "desktop.png";
  EXPECT_EQ(proc::artwork_read_path(parent), parent);
}

TEST_F(library_artwork_route, SavedPosterAndCreditFollowTheConfiguredAccountPath) {
  namespace cat = library_catalog;
  const auto original = fs::path(POLARIS_SOURCE_DIR) / "src_assets/common/assets/heroic.png";
  const auto bytes = cat::read_bytes(original, game_artwork::maximum_asset_bytes);
  const auto sha = cat::digest(bytes);
  const cat::json credit = {{"selection", "manual"}, {"credit", "Fixture artwork"}, {"image_digest", sha}};
  cat::write_media_role(appdata, LOCAL_UUID, game_artwork::kind_e::poster, cat::media_image{bytes, "image/png", credit});
  const auto image = cached(appdata, LOCAL_UUID, "poster.override.png");
  const auto receipt = cached(appdata, LOCAL_UUID, "media-poster.json");
  const auto receipt_before = cat::read_bytes(receipt, 16 * 1024);
  const auto url = artwork(LOCAL_UUID, "poster") + "?media=current";
  const auto selected = get(url);
  RecordProperty("poster_http_status", selected.code);
  RecordProperty("saved_poster_sha256", sha);
  if (selected.code == 200) RecordProperty("served_poster_sha256", cat::digest(selected.body));
  EXPECT_EQ(selected.code, 200);
  EXPECT_EQ(selected.value("Content-Type"), "image/png");
  EXPECT_EQ(cat::digest(selected.body), sha);
  if (selected.code == 200) {
    const auto etag = selected.value("ETag");
    ASSERT_FALSE(etag.empty());
    EXPECT_EQ(get(url, "artwork-fixture-key", etag).code, 304);
  }
  const auto manifest = cat::artwork_manifest(appdata, {}, LOCAL_UUID, "Homebrew", false);
  EXPECT_EQ(manifest.at("assets").at("poster").value("credit", ""), "Fixture artwork");
  EXPECT_EQ(cat::read_bytes(receipt, 16 * 1024), receipt_before);
  EXPECT_EQ(cat::digest(cat::read_bytes(image, game_artwork::maximum_asset_bytes)), sha);
  EXPECT_TRUE(seen().empty());

#ifndef _WIN32
  const auto alias = directory / "player-link";
  fs::create_directory_symlink(image.parent_path(), alias);
  EXPECT_THROW(cat::read_catalog_file(alias / image.filename(), game_artwork::maximum_asset_bytes), std::exception);
  fs::create_symlink(image, directory / "linked-file");
  EXPECT_THROW(cat::read_catalog_file(directory / "linked-file", game_artwork::maximum_asset_bytes), std::exception);
  EXPECT_THROW(cat::read_catalog_file(image, bytes.size() - 1), std::exception);
  EXPECT_THROW(cat::read_catalog_file(image.parent_path(), game_artwork::maximum_asset_bytes), std::exception);
#endif
}

#ifdef __linux__
TEST_F(library_artwork_route, SystemHomeAliasRequiresTrustedDirectoriesAndTheExactOsTarget) {
  namespace cat = library_catalog;
  const auto root = directory / "system-root";
  const auto home = root / "var/home";
  fs::create_directories(home);
  fs::create_symlink("var/home", root / "home");
  cat::catalog_fd root_fd {::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
  ASSERT_GE(root_fd.fd, 0);
  const auto open_home = [&] {
    cat::catalog_fd bound {cat::open_system_home_alias(root_fd.fd)};
    struct stat opened {}, named {};
    ASSERT_EQ(::fstat(bound.fd, &opened), 0);
    ASSERT_EQ(::stat(home.c_str(), &named), 0);
    EXPECT_EQ(opened.st_dev, named.st_dev);
    EXPECT_EQ(opened.st_ino, named.st_ino);
  };
  if (::geteuid() != 0) {
    EXPECT_THROW(open_home(), std::exception);  // A user-owned substitute cannot act as the system root.
    return;
  }
  for (const auto &target : {"var/home", "/var/home"}) {
    fs::remove(root / "home");
    fs::create_symlink(target, root / "home");
    EXPECT_NO_THROW(open_home());
  }
  fs::permissions(home, fs::perms::group_write, fs::perm_options::add);
  EXPECT_THROW(open_home(), std::exception);
  fs::permissions(home, fs::perms::group_write, fs::perm_options::remove);
  fs::remove(root / "home");
  fs::create_symlink("other/home", root / "home");
  EXPECT_THROW(open_home(), std::exception);
  fs::remove(root / "home");
  fs::create_symlink("var/home", root / "home");
  fs::rename(root / "var", root / "physical");
  fs::create_directory_symlink("physical", root / "var");
  EXPECT_THROW(open_home(), std::exception);
}
#endif

TEST_F(library_artwork_route, ServesTheCachedHeroAndRevalidatesItByEntityTag) {
  const auto hero = cached(appdata, GAME_UUID, "hero.steam.jpg");
  write_bytes(hero, JPEG);
  write_bytes(cached(appdata, GAME_UUID, "logo.steam.png"), PNG);

  const auto first = get(artwork(GAME_UUID, "hero"));
  EXPECT_EQ(first.code, 200);
  EXPECT_EQ(first.body, text(JPEG));
  EXPECT_EQ(first.value("Content-Type"), "image/jpeg");
  EXPECT_EQ(first.value("Cache-Control"), "private, no-cache");
  EXPECT_EQ(first.value("X-Content-Type-Options"), "nosniff");
  EXPECT_FALSE(first.value("Content-Security-Policy").empty());
  const auto etag = first.value("ETag");
  ASSERT_FALSE(etag.empty());
  EXPECT_EQ(etag.front(), '"');

  // The console may name the entry in either case; the cache is the entry's own uuid.
  std::string lower = GAME_UUID;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
  EXPECT_EQ(get("/api/apps/" + lower + "/artwork/hero").body, text(JPEG));

  const auto unchanged = get(artwork(GAME_UUID, "hero"), "artwork-fixture-key", etag);
  EXPECT_EQ(unchanged.code, 304);
  EXPECT_TRUE(unchanged.body.empty());
  EXPECT_EQ(unchanged.value("ETag"), etag);
  EXPECT_EQ(unchanged.value("Cache-Control"), "private, no-cache");

  // A rewritten image is a new tag under the same URL.
  auto longer = JPEG;
  longer.insert(longer.end(), {'-', 'n', 'e', 'w'});
  write_bytes(hero, longer);
  const auto rewritten = get(artwork(GAME_UUID, "hero"), "artwork-fixture-key", etag);
  EXPECT_EQ(rewritten.code, 200);
  EXPECT_EQ(rewritten.body, text(longer));
  EXPECT_NE(rewritten.value("ETag"), etag);

  const auto logo = get(artwork(GAME_UUID, "logo"));
  EXPECT_EQ(logo.code, 200);
  EXPECT_EQ(logo.value("Content-Type"), "image/png");
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty()) << "A cached image never asks Steam";
}

TEST_F(library_artwork_route, APickMadeInNovaWinsOverSteam) {
  write_bytes(cached(appdata, GAME_UUID, "hero.steam.jpg"), JPEG);
  write_bytes(cached(appdata, GAME_UUID, "hero.override.png"), PNG);
  write_bytes(cached(appdata, GAME_UUID, "logo.steam.png"), PNG);
  const auto reply = get(artwork(GAME_UUID, "hero"));
  EXPECT_EQ(reply.code, 200);
  EXPECT_EQ(reply.body, text(PNG));
  EXPECT_EQ(reply.value("Content-Type"), "image/png");
  // The entry's own art also outranks Steam's.
  write_bytes(cached(appdata, GAME_UUID, "logo.local.jpg"), JPEG);
  EXPECT_EQ(get(artwork(GAME_UUID, "logo")).body, text(JPEG));
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, AnUnknownEntryIsAMissThatFetchesNothing) {
  // Even with another entry's images cached under that uuid's name.
  write_bytes(cached(appdata, UNKNOWN_UUID, "hero.steam.jpg"), JPEG);
  expect_miss(get(artwork(UNKNOWN_UUID, "hero")));
  expect_miss(get(artwork(UNKNOWN_UUID, "logo")));
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, ServesSavedPosterAndIconAndRejectsInvalidOrUnauthorizedRequests) {
  write_bytes(cached(appdata, GAME_UUID, "poster.steam.jpg"), JPEG);
  write_bytes(cached(appdata, GAME_UUID, "icon.steam.png"), PNG);
  const auto poster = get(artwork(GAME_UUID, "poster"));
  ASSERT_EQ(poster.code, 200);
  EXPECT_EQ(poster.body, text(JPEG));
  EXPECT_EQ(poster.value("Content-Type"), "image/jpeg");
  const auto icon = get(artwork(GAME_UUID, "icon"));
  ASSERT_EQ(icon.code, 200);
  EXPECT_EQ(icon.body, text(PNG));
  EXPECT_EQ(icon.value("Content-Type"), "image/png");
  EXPECT_EQ(get(artwork(GAME_UUID, "HERO")).code, 404);
  EXPECT_EQ(get(artwork("not-a-uuid", "hero")).code, 400);
  EXPECT_EQ(get("/api/apps/..%2F..%2F..%2Fetc%2Fpasswd/artwork/hero").code, 400);
  EXPECT_EQ(get("/api/apps/%2E%2E/artwork/logo").code, 400);
  EXPECT_EQ(get("/api/apps/../artwork/hero").code, 400);
  EXPECT_EQ(get(artwork(GAME_UUID, "hero"), "").code, 401);
  EXPECT_EQ(get(artwork(GAME_UUID, "hero"), "wrong-key").code, 401);
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty()) << "No refused request may start a fill";
}

TEST_F(library_artwork_route, RemoveArtworkMeansTheConsoleNeverFetchesAgain) {
  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(appdata, OFF_UUID));
  expect_miss(get(artwork(OFF_UUID, "hero")));
  expect_miss(get(artwork(OFF_UUID, "logo")));
  // The entry's own image still shows.
  write_bytes(cached(appdata, OFF_UUID, "logo.local.png"), PNG);
  EXPECT_EQ(get(artwork(OFF_UUID, "logo")).code, 200);
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, ADesktopEntryShowsNoSteamGridDbMatchAndNeverFetches) {
  const auto apps = proc::proc.get_apps();
  const auto desktop = std::find_if(apps.begin(), apps.end(), [](const auto &app) { return app.uuid == DESKTOP_UUID; });
  ASSERT_NE(desktop, apps.end());
  ASSERT_TRUE(proc::uses_bundled_utility_artwork(*desktop));
  ASSERT_EQ(desktop->steam_appid, "660");

  write_bytes(cached(appdata, DESKTOP_UUID, "hero.steamgriddb.png"), PNG);
  expect_miss(get(artwork(DESKTOP_UUID, "hero")));
  write_bytes(cached(appdata, DESKTOP_UUID, "logo.override.png"), PNG);
  const auto logo = get(artwork(DESKTOP_UUID, "logo"));
  EXPECT_EQ(logo.code, 200);
  EXPECT_EQ(logo.body, text(PNG));
  // Nor does a game Steam does not know start one.
  expect_miss(get(artwork(LOCAL_UUID, "hero")));
  EXPECT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, MissingImagesRemainLocalUntilAPlayerSelectionIsAvailable) {
  // Even a provider that could supply artwork must see no traffic from a Library view.
  set_provider([](const provider_request_t &) -> std::optional<reply_t> { return reply_t {200, JPEG, {}}; });
  for (const auto *role : {"hero", "logo", "hero"}) expect_miss(get(artwork(GAME_UUID, role)));
  ASSERT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
  EXPECT_FALSE(fs::exists(cached(appdata, GAME_UUID, "hero.steam.jpg")));
  EXPECT_FALSE(fs::exists(cached(appdata, GAME_UUID, "logo.steam.png")));

  write_bytes(cached(appdata, GAME_UUID, "hero.override.png"), PNG);
  const auto hero = get(artwork(GAME_UUID, "hero"));
  ASSERT_EQ(hero.code, 200);
  EXPECT_EQ(hero.body, text(PNG));
  EXPECT_EQ(hero.value("Content-Type"), "image/png");
  ASSERT_FALSE(hero.value("ETag").empty());
  EXPECT_EQ(get(artwork(GAME_UUID, "hero"), "artwork-fixture-key", hero.value("ETag")).code, 304);
  expect_miss(get(artwork(GAME_UUID, "logo")));
  ASSERT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
}

TEST_F(library_artwork_route, EnablingArtworkLookupDoesNotStartAProviderOnTheNextView) {
  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(appdata, GAME_UUID));
  expect_miss(get(artwork(GAME_UUID, "hero")));
  ASSERT_TRUE(game_artwork::enable_automatic_artwork_lookup(appdata, GAME_UUID));
  ASSERT_TRUE(game_artwork::automatic_artwork_lookup_enabled(appdata, GAME_UUID));
  confighttp::forget_library_artwork_fills_for_tests();
  for (const auto *role : {"hero", "logo", "icon", "poster"}) expect_miss(get(artwork(GAME_UUID, role)));
  ASSERT_TRUE(confighttp::wait_for_library_artwork_fills_for_tests(5s));
  EXPECT_TRUE(seen().empty());
  EXPECT_FALSE(fs::exists(cached(appdata, GAME_UUID, "hero.steam.jpg")));
  EXPECT_FALSE(fs::exists(cached(appdata, GAME_UUID, "logo.steam.png")));
}

TEST(LibraryArtworkFillPlan, OnlyASteamTitlesMissingBackgroundAndLogoFromSteam) {
  const auto appdata = fs::temp_directory_path() /
    ("polaris-library-artwork-plan-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(appdata);
  auto cleanup = util::fail_guard([&] {
    std::error_code ignored;
    fs::remove_all(appdata, ignored);
  });
  proc::ctx_t game {};
  game.uuid = GAME_UUID;
  game.name = "Portal";
  game.cmd = "/usr/bin/true";
  game.steam_appid = STEAM_APPID;

  const auto plan = confighttp::library_artwork_fill_plan(appdata, game);
  ASSERT_EQ(plan.size(), 2u);
  EXPECT_EQ(plan[0].kind, game_artwork::kind_e::hero);
  EXPECT_EQ(plan[0].url, std::string(STEAM_ROOT) + "library_hero.jpg");
  EXPECT_EQ(plan[1].kind, game_artwork::kind_e::logo);
  EXPECT_EQ(plan[1].url, std::string(STEAM_ROOT) + "logo.png");
  for (const auto &request : plan) {
    EXPECT_EQ(request.provider, game_artwork::provider_e::steam);
    EXPECT_EQ(request.operation, game_artwork::providers::operation_e::download);
    EXPECT_FALSE(request.requires_authorization);
  }

  // What the cache holds from any source is not asked for again; a poster never is.
  write_bytes(cached(appdata, GAME_UUID, "hero.steamgriddb.png"), PNG);
  const auto logo_only = confighttp::library_artwork_fill_plan(appdata, game);
  ASSERT_EQ(logo_only.size(), 1u);
  EXPECT_EQ(logo_only[0].kind, game_artwork::kind_e::logo);
  write_bytes(cached(appdata, GAME_UUID, "logo.local.png"), PNG);
  EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, game).empty());

  proc::ctx_t other = game;
  other.uuid = OFF_UUID;
  EXPECT_EQ(confighttp::library_artwork_fill_plan(appdata, other).size(), 2u);
  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(appdata, OFF_UUID));
  EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, other).empty()) << "Remove artwork";
  ASSERT_TRUE(game_artwork::enable_automatic_artwork_lookup(appdata, OFF_UUID));
  EXPECT_EQ(confighttp::library_artwork_fill_plan(appdata, other).size(), 2u) << "Find artwork again";

  proc::ctx_t desktop = other;
  desktop.desktop_mirror = true;
  EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, desktop).empty());
  proc::ctx_t utility = other;
  utility.uuid = DESKTOP_UUID;
  utility.cmd.clear();
  utility.steam_appid.clear();
  EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, utility).empty());
  for (const auto *appid : {"", " ", "abc", "620; rm", "123456789012345678901"}) {
    proc::ctx_t unknown = other;
    unknown.steam_appid = appid;
    EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, unknown).empty()) << appid;
  }
  for (const auto *uuid : {"", "not-a-uuid", "../7D3E0B6C-2A41-4F88-9C15-0E6A5B4D3C21"}) {
    proc::ctx_t malformed = other;
    malformed.uuid = uuid;
    EXPECT_TRUE(confighttp::library_artwork_fill_plan(appdata, malformed).empty()) << uuid;
  }
}
