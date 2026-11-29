/**
 * @file tests/unit/test_builtin_artwork_contract.cpp
 * @brief Keep the Desktop's own artwork and the player's choices across catalog reads.
 */
#include "src/confighttp.h"
#include "src/game_library_scanner.h"
#include "src/library_catalog_api.h"
#ifdef __linux__
  #include "src/library_catalog_poster_response.h"
  #include "src/moonlight_poster.h"
  #include <cairo.h>
  #include <cstdint>
  #include <cstring>
#endif
#include "src/library_catalog_posters.h"
#include "src/utility.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

namespace {
  namespace fs = std::filesystem;
  namespace cat = library_catalog;
  using game_artwork::kind_e;
  using game_artwork::source_e;
  using nlohmann::json;

  const fs::path source_dir {POLARIS_SOURCE_DIR};
  const fs::path images = source_dir / "src_assets/common/assets";

  const auto launcher_icons = source_dir / "tests/catalog/fixtures/packages/launcher-icons.json";

  class BuiltinArtworkContract : public testing::Test {
  protected:
    fs::path root;
    proc::ctx_t desktop {};
    std::string original_config;

    void SetUp() override {
      original_config = config::sunshine.config_file;
      const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
      const auto path = fs::temp_directory_path() / ("polaris-utility-art-" + std::to_string(suffix));
      ASSERT_TRUE(fs::create_directory(path));
      root = path;
      config::sunshine.config_file = (root / "polaris.conf").string();
      desktop.uuid = FALLBACK_DESKTOP_UUID;
      desktop.name = "Low Res Desktop";
      ASSERT_TRUE(proc::uses_bundled_utility_artwork(desktop));
    }

    void TearDown() override {
      config::sunshine.config_file = original_config;
      std::error_code ignored;
      if (!root.empty()) fs::remove_all(root, ignored);
    }

    fs::path cache_file(const proc::ctx_t &app, const char *name) const {
      return game_artwork::cache_root(root) / app.uuid / name;
    }

    static void copy(const fs::path &source, const fs::path &destination) {
      fs::create_directories(destination.parent_path());
      ASSERT_TRUE(fs::copy_file(source, destination));
    }

    static void grant(cat::registry &registry, const std::string &raw) {
      const auto id = cat::parse(raw).at("id");
      const auto pin = cat::digest(raw);
      registry.change({{"action","install"}, {"id",id}, {"file",cat::media_base64(raw)}, {"pin",pin},
                       {"confirmed",pin}, {"grant",false}, {"revision",registry.snapshot()->revision}});
      registry.change({{"action","grant"}, {"id",id}, {"revision",registry.snapshot()->revision}});
    }

    // Dispatch the same catalog actions as the console. The callbacks expose only this fixture row.
    json request(cat::registry &registry, const proc::ctx_t &app, json body) const {
      body["uuid"] = app.uuid;
      return cat::request(registry, body, root, [] { return json::array(); },
        [&](const std::string &uuid) -> std::optional<cat::library_entry> {
          if (uuid != app.uuid) return std::nullopt;
          return cat::library_entry{app.uuid, app.name, proc::uses_bundled_utility_artwork(app),
                                    app.catalog_metadata, std::nullopt};
        }, [] { return std::vector<fs::path>{}; });
    }

    void expect_region(cat::registry &registry, const proc::ctx_t &app, const char *region,
                       const char *record = "") const {
      SCOPED_TRACE(app.name + " / " + app.uuid);
      const auto fields = request(registry, app, {{"action", "artwork"}}).at("metadata");
      if (!region) {
        EXPECT_FALSE(fields.contains("region")) << fields.dump();
        return;
      }
      ASSERT_TRUE(fields.contains("region")) << fields.dump();
      const auto &field = fields.at("region");
      EXPECT_EQ(field.at("value"), region);
      EXPECT_EQ(field.at("provider_id"), "fixture-game-art");
      EXPECT_EQ(field.at("match"), record);
    }

    // Check the paired manifest/packaged-byte path and the media editor's displayed bytes.
    void expect_packaged(const cat::state &state, const proc::ctx_t &app,
                         const std::string &role, const std::string *expected) const {
      SCOPED_TRACE(app.name + " / " + app.uuid + " / " + role);
      const bool utility = proc::uses_bundled_utility_artwork(app);
      const auto manifest = cat::artwork_manifest(root, state, app.uuid, app.name, utility);
      const auto *served = cat::packaged_bytes(state, manifest, role);
      const auto view = cat::read_media(root, state, app.uuid, app.name, utility, std::nullopt);
      const auto preview = cat::current_media_image(state, view, role);
      if (expected) {
        ASSERT_NE(served, nullptr);
        EXPECT_EQ(cat::digest(*served), cat::digest(*expected));
        ASSERT_TRUE(preview);
        EXPECT_EQ(cat::digest(preview->bytes), cat::digest(*expected));
      } else {
        EXPECT_FALSE(manifest.at("assets").contains(role));
        EXPECT_EQ(served, nullptr);
        EXPECT_FALSE(preview.has_value());
      }
    }
  };

  std::string read_source(const std::string &relative) {
    std::ifstream input(std::filesystem::path {POLARIS_SOURCE_DIR} / relative);
    EXPECT_TRUE(input.good()) << relative;
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
  }

  std::string read_nvhttp_source() {
    return read_source("src/nvhttp.cpp");
  }

  std::string game_artwork_access() {
    // Pin the wire name independently of the generated identifier used by the source below.
    const auto header = read_source("src/generated/polaris_v1_contract.h");
    const auto start = header.find("namespace polaris::contract::v1::game {");
    EXPECT_NE(start, std::string::npos);
    if (start == std::string::npos) return {};
    const auto end = header.find("\n}", start);
    EXPECT_NE(end, std::string::npos);
    if (end == std::string::npos) return {};
    EXPECT_NE(header.substr(start, end - start).find("inline constexpr char artwork[] = \"artwork\";"),
              std::string::npos);
    return "game[v1::game::artwork]";
  }
}  // namespace

TEST_F(BuiltinArtworkContract, ResolvesThePackagedPosterAndRetiresOnlyAutomaticMatches) {
  // Exercise the application's relative bundle lookup even in an uninstalled CI build.
  const fs::path asset_dir = fs::path{POLARIS_TEST_BIN_DIR} / "assets";
  fs::create_directories(asset_dir);
  const auto bundle = asset_dir / root.filename();
  ASSERT_TRUE(fs::create_directory(bundle));
  auto cleanup = util::fail_guard([&] { std::error_code ignored; fs::remove_all(bundle, ignored); });
  copy(images / "desktop-alt.png", bundle / "desktop-alt.png");
  desktop.image_path = (bundle.filename() / "desktop-alt.png").generic_string();
  ASSERT_EQ(cat::configured_artwork_image(desktop), bundle / "desktop-alt.png");

  // A launcher can also name a packaged file. An absent one must not supply generic art to a game.
  proc::ctx_t game {};
  game.uuid = "597689cb-3055-4e50-ba22-dd88f255ad1d";
  game.name = "Launcher";
  game.cmd = "launcher";
  ASSERT_FALSE(proc::uses_bundled_utility_artwork(game));
  copy(images / "heroic.png", bundle / "heroic.png");
  game.image_path = (bundle.filename() / "heroic.png").generic_string();
  EXPECT_EQ(cat::configured_artwork_image(game), bundle / "heroic.png");
  game.image_path = (bundle.filename() / "absent.png").generic_string();
  EXPECT_EQ(cat::configured_artwork_image(game), fs::path(game.image_path));

  const auto stale = cache_file(desktop, "hero.steamgriddb.png");
  const auto chosen = cache_file(desktop, "logo.override.png");
  const auto poster = cache_file(desktop, "poster.local.png");
  copy(images / "lutris.png", stale);
  copy(images / "heroic.png", chosen);
  cat::promote_local_artwork_poster(desktop, root);
  EXPECT_FALSE(fs::exists(stale));
  EXPECT_EQ(cat::read_bytes(poster, cat::max_package), cat::read_bytes(images / "desktop-alt.png", cat::max_package));

  desktop.image_path = (images / "desktop.png").string();
  cat::promote_local_artwork_poster(desktop, root);
  EXPECT_EQ(cat::read_bytes(poster, cat::max_package), cat::read_bytes(images / "desktop.png", cat::max_package));
  desktop.image_path.clear();
  copy(images / "lutris.png", stale);
  cat::promote_local_artwork_poster(desktop, root);
  EXPECT_FALSE(fs::exists(poster));
  EXPECT_FALSE(fs::exists(stale));
  EXPECT_EQ(cat::read_bytes(chosen, cat::max_package), cat::read_bytes(images / "heroic.png", cat::max_package));
}

TEST_F(BuiltinArtworkContract, AutomaticResolutionDoesNotSearchGamesForUtilityEntries) {
  const auto title_bytes = cat::read_bytes(images / "lutris.png", cat::max_package);
  const auto chosen_bytes = cat::read_bytes(images / "heroic.png", cat::max_package);
  const auto record = [](const char *id, const std::string &title, const char *region, const std::string &bytes) {
    const auto image = cat::media_base64(bytes);
    return json{{"id", id}, {"title", title}, {"credit", title},
                {"images", {{"poster", image}, {"hero", image}, {"logo", image}, {"icon", image}}},
                {"metadata", {{"region", region}}}};
  };
  const json pack{
    {"api", 1}, {"id", "fixture-game-art"}, {"kind", "artwork"}, {"version", "1.0.0"},
    {"name", "Fixture game covers"}, {"publisher", "Fixture"},
    {"records", json::array({record("title-match", desktop.name, "Title Shelf", title_bytes),
                             record("chosen-edition", "A different game", "Chosen Shelf", chosen_bytes)})}
  };
  cat::registry registry(root / "apps.json", root / "unused-repository.json");
  grant(registry, pack.dump());
  const auto state = registry.snapshot();
  ASSERT_TRUE(state->packages.at("fixture-game-art").active());

  auto game = desktop;
  game.uuid = "597689cb-3055-4e50-ba22-dd88f255ad1d";
  game.cmd = "fixture-game";
  game.source = "manual";
  ASSERT_FALSE(proc::uses_bundled_utility_artwork(game));
  auto legacy = desktop;
  legacy.uuid = "d5215368-b52e-48df-9cb0-09352dde20c4";
  ASSERT_TRUE(proc::uses_bundled_utility_artwork(legacy));
  auto mirror = game;
  mirror.uuid = "323d2478-2659-4077-a883-fe1299bf7af7";
  proc::set_launch_as(mirror, "desktop_display");
  ASSERT_FALSE(proc::launches_nothing(mirror));
  ASSERT_TRUE(proc::uses_bundled_utility_artwork(mirror));

  for (const auto *role : {"poster", "hero", "logo", "icon"}) {
    expect_packaged(*state, game, role, &title_bytes);
    expect_packaged(*state, desktop, role, nullptr);
    expect_packaged(*state, legacy, role, nullptr);
    expect_packaged(*state, mirror, role, nullptr);
  }
  expect_region(registry, game, "Title Shelf", "title-match");
  expect_region(registry, desktop, nullptr);
  expect_region(registry, legacy, nullptr);
  expect_region(registry, mirror, nullptr);

  // Choose a different record for this UUID. Renaming it must not lose that selection.
  const auto match = [&](const std::string &id) {
    request(registry, desktop, {{"action", "match"}, {"revision", registry.snapshot()->revision},
                               {"id", "fixture-game-art"}, {"record", id}});
  };
  match("chosen-edition");
  desktop.name = "Renamed Desktop";
  expect_packaged(*registry.snapshot(), desktop, "hero", &chosen_bytes);
  expect_region(registry, desktop, "Chosen Shelf", "chosen-edition");
  expect_packaged(*registry.snapshot(), legacy, "hero", nullptr);
  expect_region(registry, legacy, nullptr);
  expect_packaged(*registry.snapshot(), game, "hero", &title_bytes);
  expect_region(registry, game, "Title Shelf", "title-match");

  desktop.catalog_metadata = {{"region", "Player Shelf"}};
  expect_region(registry, desktop, nullptr);
  desktop.catalog_metadata = json::object();
  desktop.name = legacy.name;
  match("");
  expect_packaged(*registry.snapshot(), desktop, "hero", nullptr);
  expect_region(registry, desktop, nullptr);

  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(root, game.uuid));
  for (const auto *role : {"poster", "hero", "logo", "icon"}) {
    expect_packaged(*registry.snapshot(), game, role, nullptr);
  }
}

TEST_F(BuiltinArtworkContract, GrantedLauncherIconsDecorateThePublishedLaunchers) {
  const auto raw = cat::read_bytes(launcher_icons, cat::max_package);
  const auto records = cat::parse(raw).at("records");
  auto stock = cat::parse(cat::read_bytes(source_dir / "src_assets/linux/assets/apps.json", cat::max_package));
  confighttp::ensure_heroic_library_app(stock, game_library::launcher_install_t::native);
  const auto &rows = stock.at("apps");
  cat::registry registry(root / "apps.json", root / "unused-repository.json");
  grant(registry, raw);
  const std::array<std::string, 3> uuids{"06acc7e7-01b8-4d92-a14b-7eb14cf1c641",
                                        "b72b388b-a178-4e7a-b5a6-65fabad874f2",
                                        "e631a176-ee7d-4b79-a84f-de80d3c6ab80"};
  ASSERT_EQ(records.size(), uuids.size());
  for (size_t i = 0; i < records.size(); ++i) {
    const auto &record = records.at(i);
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const json &app) {
      return app.at("name") == record.at("title");
    });
    ASSERT_NE(row, rows.end()) << record.at("title");
    proc::ctx_t launcher{};
    launcher.uuid = uuids.at(i);
    launcher.name = row->at("name").get<std::string>();
    launcher.cmd = cat::field_text(*row, "cmd");
    launcher.source = cat::field_text(*row, "source");
    launcher.detached = row->at("detached").get<std::vector<std::string>>();
    proc::set_launch_as(launcher, cat::field_text(*row, "launch-as"));
    ASSERT_FALSE(launcher.detached.empty());
    ASSERT_FALSE(proc::launches_nothing(launcher));
    ASSERT_FALSE(proc::uses_bundled_utility_artwork(launcher));
    const auto icon = cat::decode64(record.at("images").at("icon").get<std::string>(), cat::max_package);
    expect_packaged(*registry.snapshot(), launcher, "icon", &icon);
    const auto tags = request(registry, launcher, {{"action", "artwork"}}).at("metadata").at("tags");
    EXPECT_EQ(tags.at("value"), json::array({"Launcher"}));
    EXPECT_EQ(tags.at("match"), record.at("id"));
  }
}

TEST_F(BuiltinArtworkContract, UtilityEntriesNeverAdvertiseOrServeAnAutomaticMatch) {
  const auto stale = cache_file(desktop, "hero.steamgriddb.png");
  copy(images / "lutris.png", stale);
  const auto picked = cat::read_bytes(images / "heroic.png", cat::max_package);
  cat::registry registry(root / "apps.json", root / "unused-repository.json");
  const auto initial = request(registry, desktop, {{"action", "media"}});
  request(registry, desktop, {{"action", "media-save"}, {"role", "logo"}, {"choice", "local"},
                             {"image", cat::media_base64(picked)}, {"revision", initial.at("revision")},
                             {"media_revision", initial.at("media_revision")}});
  const auto state = *registry.snapshot();
  const bool utility = proc::uses_bundled_utility_artwork(desktop);
  const auto manifest = cat::artwork_manifest(root, state, desktop.uuid, desktop.name, utility);
  EXPECT_FALSE(manifest.at("assets").contains("hero"));
  const auto &logo = manifest.at("assets").at("logo");
  EXPECT_EQ(logo.at("source"), "override");
  EXPECT_EQ(logo.at("selection"), "local");
  EXPECT_EQ(logo.at("url"), "/polaris/v1/games/" + desktop.uuid + "/artwork/logo");
  EXPECT_EQ(cat::packaged_bytes(state, manifest, "logo"), nullptr);
  const auto cached = game_artwork::find_cached_asset(root, desktop.uuid, kind_e::logo);
  ASSERT_TRUE(cached);
  EXPECT_EQ(cached->source, source_e::override);
  EXPECT_EQ(cat::read_bytes(cached->path, cat::max_package), picked);
  const auto view = cat::read_media(root, state, desktop.uuid, desktop.name, utility, std::nullopt);
  EXPECT_FALSE(cat::current_media_image(state, view, "hero"));
  const auto preview = cat::current_media_image(state, view, "logo");
  ASSERT_TRUE(preview);
  EXPECT_EQ(preview->bytes, picked);
  const auto after_save = request(registry, desktop, {{"action", "media"}});
  json reset{{"action", "media-preview"}, {"role", "logo"}, {"choice", "automatic"},
             {"revision", after_save.at("revision")}, {"media_revision", after_save.at("media_revision")}};
  const auto review = request(registry, desktop, reset);
  reset["action"] = "media-save";
  reset["automatic_review"] = review.at("automatic_review");
  request(registry, desktop, reset);
  expect_packaged(*registry.snapshot(), desktop, "logo", nullptr);
  EXPECT_TRUE(fs::exists(stale)) << "Pure reads filter even a stale file that still exists";
}


#ifdef __linux__
namespace {
  // Capture the actual HTTP writer used by the paired client, Moonlight and console.
  struct poster_reply {
    SimpleWeb::StatusCode status {};
    SimpleWeb::CaseInsensitiveMultimap headers;
    std::string bytes;
    void write(SimpleWeb::StatusCode code, const std::string &body, const SimpleWeb::CaseInsensitiveMultimap &fields) {
      status = code;
      bytes = body;
      headers = fields;
    }
    void write(SimpleWeb::StatusCode code, const SimpleWeb::CaseInsensitiveMultimap &fields) {
      write(code, {}, fields);
    }
  };
  struct poster_request { SimpleWeb::CaseInsensitiveMultimap header; };

  poster_reply read_poster(const fs::path &root, const cat::state &state, const proc::ctx_t &app,
                           bool legacy, const std::string &if_none_match = {}) {
    auto response = std::make_shared<poster_reply>();
    auto req = std::make_shared<poster_request>();
    if (!if_none_match.empty()) req->header.emplace("If-None-Match", if_none_match);
    std::function<std::string()> missing;
    if (legacy) missing = [&] {
      return moonlight_poster::title_png(app.name, images / "moonlight-polaris-mark.png",
                                         images / moonlight_poster::font_asset);
    };
    cat::write_current_poster(response, req, root, state, app, {}, missing);
    return *response;
  }
}

TEST_F(BuiltinArtworkContract, MoonlightMissingTitleIsPresentationOnlyAndTracksOneSavedUuid) {
  using status = SimpleWeb::StatusCode;
  cat::registry registry(root / "apps.json", root / "unused-repository.json");
  proc::ctx_t game {};
  game.uuid = "597689cb-3055-4e50-ba22-dd88f255ad1d";
  game.name = "Longshot";
  game.cmd = "fixture";
  auto namesake = game;
  namesake.uuid = "0dd44e73-cd11-44e1-80bb-65535fcaba20";
  namesake.image_path = (images / "heroic.png").string();
  const auto original = cat::read_bytes(images / "heroic.png", cat::max_package);
  const auto chosen = cat::read_bytes(images / "lutris.png", cat::max_package);
  const auto state = registry.snapshot();
  const auto before = request(registry, game, {{"action", "media"}});
  ASSERT_TRUE(before.at("assets").empty());
  const auto missing = read_poster(root, *state, game, true);
  ASSERT_EQ(missing.status, status::success_ok);
  EXPECT_NE(missing.bytes, cat::read_bytes(images / "box.png", cat::max_package));
  ASSERT_NE(missing.headers.find("Content-Type"), missing.headers.end());
  EXPECT_EQ(missing.headers.find("Content-Type")->second, "image/png");
  EXPECT_EQ(read_poster(root, *state, namesake, true).bytes, original);
  ASSERT_NE(missing.headers.find("ETag"), missing.headers.end());
  const auto old_tag = missing.headers.find("ETag")->second;
  EXPECT_EQ(read_poster(root, *state, game, true, old_tag).status, status::redirection_not_modified);
  EXPECT_EQ(read_poster(root, *state, game, false).status, status::client_error_not_found);
  EXPECT_FALSE(fs::exists(game_artwork::cache_root(root) / game.uuid));
  EXPECT_EQ(request(registry, game, {{"action", "media"}}), before);

  request(registry, game, {{"action","media-save"},{"role","poster"},{"choice","local"},
    {"image",cat::media_base64(chosen)},{"revision",before.at("revision")},{"media_revision",before.at("media_revision")}});
  const auto saved = read_poster(root, *state, game, true, old_tag);
  EXPECT_EQ(saved.status, status::success_ok);
  EXPECT_EQ(saved.bytes, chosen);
  EXPECT_EQ(read_poster(root, *state, game, false).bytes, chosen);
  ASSERT_NE(saved.headers.find("ETag"), saved.headers.end());
  EXPECT_NE(saved.headers.find("ETag")->second, old_tag);
  EXPECT_EQ(request(registry, game, {{"action", "media"}}).at("assets").size(), 1u);

  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(root, game.uuid));
  EXPECT_EQ(read_poster(root, *state, game, true, saved.headers.find("ETag")->second).bytes, missing.bytes);
  EXPECT_EQ(read_poster(root, *state, game, false).status, status::client_error_not_found);
  EXPECT_FALSE(game_artwork::automatic_artwork_lookup_enabled(root, game.uuid));
  EXPECT_TRUE(request(registry, game, {{"action", "media"}}).at("assets").empty());
  EXPECT_EQ(read_poster(root, *state, namesake, true).bytes, original);
  game.name = "A Different Saved Title";
  EXPECT_NE(read_poster(root, *state, game, true).bytes, missing.bytes);
}

TEST_F(BuiltinArtworkContract, MoonlightReadsIndependentlySuppliedArtworkAndHonorsRevokeAndRemoval) {
  using status = SimpleWeb::StatusCode;
  proc::ctx_t launcher {};
  launcher.uuid = "597689cb-3055-4e50-ba22-dd88f255ad1d";
  launcher.name = "Steam Big Picture";
  launcher.cmd = "fixture-game";
  const auto raw = cat::read_bytes(launcher_icons, cat::max_package);
  const auto records = cat::parse(raw).at("records");
  auto steam = std::find_if(records.begin(), records.end(), [](const auto &r) { return r.at("id") == "steam"; });
  ASSERT_NE(steam, records.end());
  const auto packed = cat::decode64(steam->at("images").at("poster").get<std::string>(), cat::max_package);
  cat::registry registry(root / "apps.json", root / "unused-repository.json");
  const auto fallback = read_poster(root, *registry.snapshot(), launcher, true).bytes;
  EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, false).status, status::client_error_not_found);
  grant(registry, raw);
  const auto change = [&](std::string action) {
    registry.change({{"action",action},{"id","launcher-icons"},{"revision",registry.snapshot()->revision}});
  };
  EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, true).bytes, packed);
  EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, false).bytes, packed);
  const auto roles = cat::artwork_manifest(root, *registry.snapshot(), launcher.uuid, launcher.name, false,
                                           proc::artwork_launcher_record(launcher)).at("assets");
  ASSERT_EQ(roles.size(), 4u);
  for (auto role : {"poster","hero","logo","icon"}) EXPECT_TRUE(roles.contains(role));
  auto lookalike = launcher;
  lookalike.uuid = "0dd44e73-cd11-44e1-80bb-65535fcaba20";
  lookalike.name = "Another title";
  EXPECT_EQ(read_poster(root, *registry.snapshot(), lookalike, false).status, status::client_error_not_found);
  for (const auto *action : {"disable", "enable", "revoke", "grant"}) {
    change(action);
    const bool active = registry.snapshot()->packages.at("launcher-icons").active();
    EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, true).bytes, active ? packed : fallback) << action;
  }
  ASSERT_TRUE(game_artwork::remove_downloaded_artwork(root, launcher.uuid));
  EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, true).bytes, fallback);
  EXPECT_EQ(read_poster(root, *registry.snapshot(), launcher, false).status, status::client_error_not_found);
  // The real configured Desktop picture stays the Desktop picture.
  desktop.image_path = (images / "desktop.png").string();
  EXPECT_EQ(read_poster(root, *registry.snapshot(), desktop, true).bytes,
            cat::read_bytes(images / "desktop.png", cat::max_package));
}

TEST(MoonlightPoster, PreservesTheMarkAndDirectionsWhileKeepingTheFullTitle) {
  // Fontconfig can enumerate a WOFF2 file even when Pango filters its wrapper out.
  // Keep the genuine, natively shapeable Inter file on the same route as the host.
  const auto face = cat::read_bytes(images / moonlight_poster::font_asset, cat::max_package);
  ASSERT_EQ(face.substr(0, 4), std::string("\x00\x01\x00\x00", 4));
  const auto render = [](std::string_view name) {
    return moonlight_poster::title_png(name, images / "moonlight-polaris-mark.png",
                                      images / moonlight_poster::font_asset);
  };
  const auto read = [](void *closure, unsigned char *dest, unsigned int length) -> cairo_status_t {
    auto &bytes = *static_cast<std::string_view *>(closure);
    if (length > bytes.size()) return CAIRO_STATUS_READ_ERROR;
    std::memcpy(dest, bytes.data(), length);
    bytes.remove_prefix(length);
    return CAIRO_STATUS_SUCCESS;
  };
  const std::array<std::string, 5> titles {"Longshot", "رحلة صانع الساعات الأخيرة", "時計職人の最後の大冒険　星の海と約束の帰還　決定版",
                                           "Clockmaker's", "Clockmaker’s"};
  for (size_t i = 0; i < titles.size(); ++i) {
    SCOPED_TRACE(titles[i]);
    const std::string bytes = render(titles[i]);
    std::string_view data = bytes;
    std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> image {
      cairo_image_surface_create_from_png_stream(read, &data), cairo_surface_destroy};
    ASSERT_EQ(cairo_surface_status(image.get()), CAIRO_STATUS_SUCCESS);
    ASSERT_EQ(cairo_image_surface_get_width(image.get()), 400);
    ASSERT_EQ(cairo_image_surface_get_height(image.get()), 600);
    ASSERT_EQ(cairo_image_surface_get_format(image.get()), CAIRO_FORMAT_RGB24);
    const int stride = cairo_image_surface_get_stride(image.get());
    const auto *pixels = cairo_image_surface_get_data(image.get());
    int mark = 0, rule = 0, title = 0;
    int title_lines = 0, last_ink_row = -100, rightmost_ink = 0;
    const int rule_left = i == 1 ? 324 : 40;
    for (int y = 0; y < 600; ++y) {
      bool has_title_ink = false;
      for (int x = 0; x < 400; ++x) {
        uint32_t pixel;
        std::memcpy(&pixel, pixels + y * stride + 4 * x, sizeof pixel);
        pixel &= 0x00ffffff;
        if (pixel == 0x2a2840) continue;
        if (y < 160) {
          ASSERT_TRUE(x >= 40 && x < 152 && y >= 56 && y < 158);
          if (pixel == 0xc8d6e5) ++mark;
        } else if (pixel == 0x7c73ff) {
          ASSERT_TRUE(x >= rule_left && x < rule_left + 36);
          ++rule;
        } else {
          ASSERT_TRUE(y < 490 && x >= 38 && x < 362);
          ++title;
          has_title_ink = true;
          rightmost_ink = std::max(x, rightmost_ink);
        }
      }
      if (has_title_ink) {
        if (y - last_ink_row > 6) ++title_lines;
        last_ink_row = y;
      }
    }
    if (i == 1) EXPECT_GE(rightmost_ink, 354);
    if (i >= 3) EXPECT_EQ(title_lines, 1) << "A modest fit should keep the whole possessive on one line.";
    EXPECT_GT(mark, 1000);
    EXPECT_EQ(rule, 36 * 3);
    EXPECT_GT(title, 200);
  }
  const auto prefix = std::string(220, 'A');
  EXPECT_NE(render(prefix + "I"), render(prefix + "Z"));
  // Titles are plain text. A literal tag and a combining sequence remain part of their names.
  EXPECT_NE(render("Café <旅>"), render("Café"));
}
#endif

TEST_F(BuiltinArtworkContract, OnlyOneParticularGameIsGivenACompletionTime) {
  // A launcher's title found a game that shares its name: the Heroic entry was served the
  // completion time of a game called Heroic Dungeon, and asked the lookup again for it.
  const auto source = read_nvhttp_source();
  const auto guard = source.find("if (!proc::uses_bundled_utility_artwork(app) && proc::is_one_game(app)) {");
  ASSERT_NE(guard, std::string::npos);
  const auto lookup = "beat_time_for_app(app, " + game_artwork_access() + ")";
  const auto call = source.find(lookup);
  ASSERT_NE(call, std::string::npos);
  // The lookup is the first statement inside that guard, and the library asks nowhere else.
  EXPECT_GT(call, guard);
  EXPECT_LT(call - guard, 200U);
  EXPECT_EQ(source.find(lookup, call + 1), std::string::npos);
}
