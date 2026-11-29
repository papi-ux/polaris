#include "epic_library.h"
#include "library_catalog_api.h"
#include "library_catalog_artwork_retry.h"
#include "library_catalog_reorder.h"
#include "process_app_identity.h"

#include <gtest/gtest.h>
#include <atomic>
#include <thread>

namespace {
  namespace cat = library_catalog;
  namespace fs = std::filesystem;
  using json = nlohmann::json;
  using install = game_library::launcher_install_t;
  const fs::path assets = CATALOG_ASSETS;
  const std::string native_id = "221a8da3-8627-44e2-b0cc-89ba296e913e";
  const std::string flatpak_id = "15430a34-0195-430d-81fb-93c014cfbaba";
  const std::string control_id = "5aae5426-a1e0-4819-8bbf-b33e0c89648f";

  void write_bytes(const fs::path &path, const std::string &bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    ASSERT_TRUE(out.good());
  }

  std::string encode(const std::string &bytes) {
    std::string result(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int size = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(result.data()),
      reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()));
    result.resize(size);
    return result;
  }

  class Catalog : public testing::Test {
  protected:
    fs::path root, apps, home;
    std::unique_ptr<cat::registry> registry;
    int library_reads = 0, homes_requested = 0;

    void SetUp() override {
      unsigned char nonce[12];
      ASSERT_EQ(RAND_bytes(nonce, sizeof(nonce)), 1);
      root = fs::temp_directory_path() / ("polaris-catalog-" + cat::hex(nonce, sizeof(nonce)));
      ASSERT_TRUE(fs::create_directory(root));
      apps = root / "apps.json";
      home = root / "launcher-home";
      write_bytes(apps, json{{"apps", json::array({{{"name", "Local game"}, {"uuid", control_id}, {"cmd", "manual-game"}}})}}.dump());
      registry = std::make_unique<cat::registry>(apps, assets);
    }

    void TearDown() override {
      std::error_code ec;
      if (!root.empty()) fs::remove_all(root, ec);
    }

    json rows() const {
      return json::parse(cat::read_bytes(apps, cat::max_state)).at("apps");
    }

    json request(const json &body) {
      return cat::request(*registry, body, root, [&] { ++library_reads; return rows(); },
        [&](const std::string &uuid) -> std::optional<cat::library_entry> {
          const auto state = registry->snapshot();
          for (const auto &row : rows())
            if (state->visible(row) && row.at("uuid") == uuid) return cat::library_entry {uuid, row.at("name"), false, cat::saved_metadata(row)};
          return {};
        }, [&] { ++homes_requested; return std::vector<fs::path>{home}; });
    }

    json install_spec(json bytes, const std::string &action = "install", bool grant = true) {
      auto review = bytes;
      review["action"] = "inspect";
      const auto info = request(review).at("candidate");
      bytes.update(json{{"action",action},{"id",info.at("id")},{"confirmed",info.at("digest")},
                        {"grant",false},{"revision",registry->snapshot()->revision}});
      auto installed = request(bytes);
      return grant ? change("grant",info.at("id")) : installed;
    }

    json change(std::string action, std::string id, json extra = json::object()) {
      extra.update(json{{"action", std::move(action)}, {"id", std::move(id)}, {"revision", registry->snapshot()->revision}});
      return request(extra);
    }

    json bundled(std::string id, bool grant = true) {
      return install_spec({{"file",encode(cat::read_bytes(assets/(id+".json"),cat::max_package))}}, "install", grant);
    }

    json external(const json &data, std::string action = "install", bool grant = true, std::string pin = {}) {
      return install_spec({{"file", encode(data.dump())}, {"pin", pin.empty() ? cat::digest(data.dump()) : pin}}, action, grant);
    }

    json spec(std::string id) const {
      return json::parse(cat::read_bytes(assets / (id + ".json"), cat::max_package));
    }

    void seed_launcher() {
      const auto common = json{{"app_name","CatalogNative"}, {"title","Local Native"}, {"platform","Windows"},{"is_dlc",false}};
      const auto flat = json{{"app_name","CatalogFlatpak"}, {"title","Local Flatpak"}, {"platform","Windows"},{"is_dlc",false}};
      write_bytes(home / ".config/heroic/legendaryConfig/legendary/installed.json", json{{"CatalogNative", common}}.dump());
      write_bytes(home / ".var/app/com.heroicgameslauncher.hgl/config/heroic/legendaryConfig/legendary/installed.json",
                  json{{"CatalogFlatpak",flat},{"CatalogNative",common}}.dump());
    }

    std::vector<game_library::heroic_game_t> scan() const {
      auto found = cat::discover_sources(*registry->snapshot(),rows(),[&] { return std::vector<fs::path>{home}; });
      std::vector<game_library::heroic_game_t> games;
      for (const auto &v : found.at("heroic_games")) {
        auto game = *game_library::heroic_game_from_metadata(cat::field_text(v,"app_name"),cat::field_text(v,"store"),cat::field_text(v,"runner"),cat::field_text(v,"install"));
        game.name = v.at("name"); games.push_back(std::move(game));
      }
      return games;
    }

    std::optional<game_library::heroic_game_t> prepare(json &app, const json &review, const json &existing) const {
      const auto found = cat::prepare_import(*registry->snapshot(),json::array({review}),existing,
        [&] { return std::vector<fs::path>{home}; },[](auto &,const auto &){});
      if (found.empty()) return {};
      for (auto &[key,value] : found.at(0).items()) if (key != "uuid") app[key] = value;
      return game_library::heroic_game_from_metadata(cat::field_text(app,"heroic-app-name"),cat::field_text(app,"heroic-store"),cat::field_text(app,"heroic-runner"),cat::field_text(app,"heroic-install"));
    }

    json manifest(const std::string &uuid = control_id) {
      return request({{"action","artwork"},{"uuid",uuid}}).at("manifest");
    }
  };

  TEST_F(Catalog, AutomaticArtworkUpgradeRequiresTheNewPermissionAndASeparateGrant) {
    for (const auto &[id,api] : std::map<std::string,int>{{"steamgriddb",3},{"libretro-artwork",10}}) {
      const auto adapter = id == "steamgriddb" ? "steamgriddb" : "libretro";
      const auto roles = id == "steamgriddb" ? json::array({"poster","hero","logo","icon"}) : json::array({"poster"});
      const auto permissions = id == "steamgriddb" ? json::array({"lookup-selected-game","read-provider-artwork"}) :
                                                     json::array({"read-selected-system-database","read-selected-box-art"});
      json old{{"id",id},{"api",api},{"kind","artwork"},{"name",id},{"publisher","Polaris"},{"version","1.0.0"},
               {"provider",adapter},{"roles",roles},{"permissions",permissions}};
      external(old);
      auto updated = old;
      updated["version"] = "1.1.0";
      updated["api"] = 13;
      EXPECT_THROW(external(updated,"update"),std::exception);
      updated["permissions"].push_back("fill-missing-artwork");
      auto wrong = updated;
      wrong["roles"].push_back("banner");
      EXPECT_THROW(external(wrong,"update"),std::exception);
      external(updated,"update",false);
      EXPECT_FALSE(registry->snapshot()->packages.at(id).active());
      change("grant",id);
      EXPECT_TRUE(registry->snapshot()->packages.at(id).active());
      old["version"] = "1.9.0";
      EXPECT_THROW(external(old,"update"),std::exception);
      EXPECT_EQ(registry->snapshot()->packages.at(id).info.at("version"),"1.1.0");
    }
    const auto revision = registry->snapshot()->revision;
    registry->set_artwork_autofill(revision,false);
    EXPECT_THROW(registry->set_artwork_autofill(revision,true),std::exception);
    registry = std::make_unique<cat::registry>(apps,assets);
    EXPECT_FALSE(registry->snapshot()->artwork_autofill);
  }

  TEST_F(Catalog, FullNegativeArtworkCacheVisitsLaterGamesAndHonorsProviderBackoffAfterRestart) {
    const std::string adapter = "steamgriddb";
    const std::vector<std::string> uuids = {flatpak_id,native_id,control_id,"faae5426-a1e0-4819-8bbf-b33e0c89648f"};
    std::vector<std::string> attempted;
    {
      cat::autofill::retry_windows retry(2);
      retry.open(apps);
      for (const auto &uuid : uuids) {
        const auto key = cat::digest(uuid);
        if (retry.skip(key,adapter,uuid)) continue;
        attempted.push_back(uuid);
        if (uuid != uuids.back()) retry.miss(key,adapter,uuid);
      }
      EXPECT_EQ(attempted,uuids);
      retry.unavailable(adapter,std::chrono::seconds(125));
    }
    cat::autofill::retry_windows restored(2);
    restored.open(apps);
    EXPECT_TRUE(restored.blocked(adapter));
    EXPECT_FALSE(restored.blocked("libretro-artwork"));
    EXPECT_GE(restored.wait().count(),124);
    EXPECT_LE(restored.wait().count(),126);
    for (size_t i=0;i<3;++i) EXPECT_TRUE(restored.skip(cat::digest(uuids[i]),adapter,uuids[i]));
    EXPECT_FALSE(restored.skip(cat::digest(uuids.back()),adapter,uuids.back()));
    const auto saved = cat::parse(cat::read_catalog_file(apps.string()+".artwork-retry-v1.json",512*1024));
    EXPECT_EQ(saved.at("entries").size(),2);
    EXPECT_EQ(saved.at("cursors").size(),1);
    EXPECT_EQ(saved.at("backoff").size(),1);
  }

  // Default-cover IDs from the host for this four-row library. The standalone
  // suite uses these vectors without pulling in the host logging/Boost stack.
  auto reorder_candidates(const std::string &name, const std::string &image, int index) {
#ifdef CATALOG_HOST_IDENTITY
    return proc::calculate_app_id(name, image, index);
#else
    static const std::map<std::string, std::array<std::string, 5>> ids {
      {"Same title", {"2107007822", "784964579", "1506716533", "1060635953", "1212102055"}},
      {"Control A", {"1981993486", "320196852", "1678958690", "48516648", "1977843378"}},
      {"Control B", {"282360908", "943227703", "1329574817", "701046245", "1590570355"}},
    };
    if (!image.empty()) throw std::logic_error("Unexpected fixture cover");
    const auto &values = ids.at(name);
    return std::make_tuple(values.front(), values.at(index + 1));
#endif
  }

  struct PublishedGame {
    std::string uuid, name, image_path, id;
  };

  std::vector<PublishedGame> published_games(const json &rows) {
    std::vector<PublishedGame> result;
    std::set<std::string> used;
    for (const auto &row : rows) {
      PublishedGame game {row.at("uuid"), row.at("name"), row.value("image-path", ""), {}};
      auto [primary, alternate] = reorder_candidates(game.name, game.image_path, static_cast<int>(result.size()));
      game.id = used.contains(primary) ? alternate : primary;
      used.insert(game.id);
      result.push_back(std::move(game));
    }
    return result;
  }

  class CatalogReorder : public Catalog {
  protected:
    const std::string a = "4c95893c-6a52-42e5-83b2-2c790ae3c997", b = "81183f5f-e28b-4e6a-a1bf-9fa76df02651";
    json heroic, manual, control_a, control_b;

    void SetUp() override {
      Catalog::SetUp();
      heroic = {{"uuid",native_id},{"name","Same title"},{"source","heroic"},{"heroic-store","epic"},
                {"heroic-install","native"},{"heroic-app-name","CatalogNative"},{"catalog-region","Player edit"},
                {"catalog-source-id","heroic-epic"},{"catalog-record-id","heroic:epic:CatalogNative"}};
      manual = {{"uuid",control_id},{"name","Same title"},{"source","manual"},{"cmd","manual-marker"}};
      control_a = {{"uuid",a},{"name","Control A"},{"genres",{"Action"}}};
      control_b = {{"uuid",b},{"name","Control B"},{"last-launched",42}};
      store({heroic, manual, control_a, control_b});
    }

    void store(const json &games) {
      write_bytes(apps, json{{"apps",games},{"env",{{"PLAYER_SETTING","kept"}}}}.dump(2));
    }

    void save(const json &order) {
      auto tree = json::parse(cat::read_bytes(apps,cat::max_state));
      auto &games = tree.at("apps");
      games = cat::reorder_visible_apps(games, order, *registry->snapshot(), published_games(games), reorder_candidates);
      write_bytes(apps,tree.dump(2));
    }

    void hide_heroic() {
      const auto preview = request({{"action","preview-hide"},{"id","heroic-epic"}});
      ASSERT_EQ(preview.at("games").size(),1u);
      EXPECT_EQ(preview.at("games").front().at("uuid"),native_id);
      change("hide","heroic-epic",{{"review",preview.at("review")}});
    }

    void expect_library(const json &expected, const json &visible) {
      auto tree = json::parse(cat::read_bytes(apps,cat::max_state));
      std::map<std::string, std::string> actual;
      for (const auto &g : published_games(tree.at("apps"))) actual.emplace(g.uuid,g.id);
      const std::map<std::string,std::string> expected_ids {{native_id,"2107007822"}, {control_id,"1506716533"},
                                                             {a,"1981993486"}, {b,"282360908"}};
      EXPECT_EQ(actual, expected_ids) << "Numeric launch IDs must keep their original UUID owners";
      EXPECT_EQ(tree.at("apps"), expected);
      EXPECT_EQ(tree.at("env").at("PLAYER_SETTING"), "kept");
      cat::project_apps(tree,*registry->snapshot(), [](const std::string &) { return cat::metadata_match {true, {}}; });
      EXPECT_EQ(tree.at("apps"), visible);
    }
  };

  TEST_F(CatalogReorder, KeepsLaunchIdsWhenThePlayerReordersOtherGamesWhileASourceIsHidden) {
    const json first = {heroic,manual,control_a,control_b}, swapped = {heroic,manual,control_b,control_a};
    expect_library(first,first);
    bundled("heroic-epic");
    change("disable","heroic-epic");
    hide_heroic();
    expect_library(first, {manual,control_a,control_b});
    save({control_id,b,a});
    expect_library(swapped, {manual,control_b,control_a});
    change("enable","heroic-epic");
    change("undo-hide","heroic-epic");
    expect_library(swapped,swapped);
    hide_heroic();
    change("remove","heroic-epic");
    expect_library(swapped, {manual,control_b,control_a});
    save({control_id,a,b});
    expect_library(first, {manual,control_a,control_b});
    bundled("heroic-epic");
    expect_library(first, {manual,control_a,control_b});
    change("undo-hide","heroic-epic");
    expect_library(first,first);
  }

  TEST_F(CatalogReorder, RefusesRequestsThatWouldReassignAPrimaryOrIndexedId) {
    const auto original = cat::read_bytes(apps,cat::max_state);
    EXPECT_THROW(save({control_id,native_id,a,b}),std::exception);
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),original);
    EXPECT_THROW(save({native_id,a,control_id,b}),std::exception);
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),original);
    save({native_id,control_id,b,a});
    const json swapped = {heroic,manual,control_b,control_a};
    expect_library(swapped,swapped);
  }

  TEST_F(CatalogReorder, RejectsStaleIncompleteAndAmbiguousProjectionsWithoutWriting) {
    bundled("heroic-epic");
    change("disable","heroic-epic");
    hide_heroic();
    const auto hidden = cat::read_bytes(apps,cat::max_state);
    for (const json &bad : std::vector<json>{{native_id,control_id,b,a}, {control_id,b}, {b,control_id,b},
                                              {control_id,b,"unknown"}, {nullptr,b,a}}) {
      EXPECT_THROW(save(bad),std::exception) << bad;
      EXPECT_EQ(cat::read_bytes(apps,cat::max_state),hidden);
    }
    change("enable","heroic-epic");
    change("undo-hide","heroic-epic");
    EXPECT_THROW(save({control_id,b,a}),std::exception);
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),hidden);
    control_b["uuid"] = a;
    store({heroic,manual,control_a,control_b});
    const auto ambiguous = cat::read_bytes(apps,cat::max_state);
    EXPECT_THROW(save({native_id,control_id,a,a}),std::exception);
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),ambiguous);
    control_b["uuid"] = "4C95893C-6A52-42E5-83B2-2C790AE3C997";
    store({heroic,manual,control_a,control_b});
    const auto case_alias = cat::read_bytes(apps,cat::max_state);
    EXPECT_THROW(save({native_id,control_id,a,control_b.at("uuid")}),std::exception);
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),case_alias);
  }

  TEST(CatalogReorderInput, InterpretsOnlyHostEnvironmentReferencesAndEscapedDollars) {
    const std::map<std::string, std::string> vars {{"GAME", "Control B"}, {"K(A)", "art"}};
    const auto lookup = [&](const std::string &name) {
      const auto it = vars.find(name);
      return it == vars.end() ? std::string {} : it->second;
    };
    EXPECT_EQ(cat::expand_reorder_value("$(GAME)/$(K(A)).png",lookup), "Control B/art.png");
    EXPECT_EQ(cat::expand_reorder_value("$$(GAME) $$5 $ tail$",lookup), "$(GAME) $5 $ tail$");
    EXPECT_EQ(cat::expand_reorder_value("$(UNSET)$(GAME)",lookup), "Control B");
    EXPECT_THROW(cat::expand_reorder_value("$(unclosed",lookup),std::invalid_argument);
  }

  TEST_F(CatalogReorder, DistinguishesGeneratedHostEntriesFromStaleTrailingSavedGames) {
    const auto games = rows();
    auto host = published_games(games);
    auto shortened = games;
    shortened.erase(3);
    EXPECT_THROW(cat::reorder_visible_apps(shortened, {native_id,control_id,a}, *registry->snapshot(),
                 host,reorder_candidates,{"host-entry"}),std::invalid_argument);
    host.push_back({"host-entry","Runtime entry",{},"77"});
    const json swapped = {heroic,manual,control_b,control_a};
    EXPECT_EQ(cat::reorder_visible_apps(games, {native_id,control_id,b,a}, *registry->snapshot(),
              host,reorder_candidates,{"host-entry"}),swapped);
    host.back().id = host.front().id;
    EXPECT_THROW(cat::reorder_visible_apps(games, {native_id,control_id,b,a}, *registry->snapshot(),
                 host,reorder_candidates,{"host-entry"}),std::invalid_argument);
  }

#ifdef __linux__
  TEST_F(Catalog, MangoHudUsesGrantedPerGameSelectionsWithoutEditingTheLibrary) {
    const auto before = cat::read_bytes(apps, cat::max_state);
    const json tool = {{"api",8},{"id","mangohud"},{"kind","tool"},{"name","MangoHud"},{"publisher","Polaris"},
                       {"version","1.0.0"},{"tool","per-game-mangohud"},{"permissions",{"configure-selected-game-overlay"}}};
    auto invalid = tool;
    invalid["command"] = "mangohud";
    EXPECT_THROW(external(invalid), std::exception);
    external(tool, "install", false);
    auto rev = [&] { return registry->snapshot()->revision; };
    EXPECT_THROW(registry->set_mangohud(rev(), control_id, true), std::exception);
    change("grant", "mangohud");
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(control_id));
    const auto reviewed = rev();
    registry->set_mangohud(reviewed, control_id, true);
    EXPECT_THROW(registry->set_mangohud(reviewed, native_id, true), std::exception);
    EXPECT_TRUE(registry->snapshot()->requests_mangohud(control_id));
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(native_id));
    EXPECT_THROW(request({{"action","run"},{"id","mangohud"}}), std::exception);
    EXPECT_EQ(library_reads, 0);
    registry = std::make_unique<cat::registry>(apps, assets);
    EXPECT_TRUE(registry->snapshot()->requests_mangohud(control_id));
    change("revoke", "mangohud");
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(control_id));
    change("grant", "mangohud");
    change("disable", "mangohud");
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(control_id));
    change("enable", "mangohud");
    EXPECT_TRUE(registry->snapshot()->requests_mangohud(control_id));
    registry->set_mangohud(rev(), control_id, false);
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(control_id));
    registry->set_mangohud(rev(), control_id, true);
    change("remove", "mangohud");
    external(tool);
    EXPECT_FALSE(registry->snapshot()->requests_mangohud(control_id));
    EXPECT_EQ(cat::read_bytes(apps, cat::max_state), before);
  }
#endif

  TEST_F(Catalog, MigratesAndPreservesThePublishedEntriesAndRoutesThroughEveryTransition) {
    seed_launcher();
    auto existing = rows();
    EXPECT_TRUE(scan().empty());
    const auto before = game_library::scan_heroic_games({home},{{"epic",install::native},{"epic",install::flatpak}});
    ASSERT_EQ(before.size(), 2u);
    for (const auto &entry : before) {
      const bool flat = entry.install == install::flatpak;
      json row = cat::heroic_row(entry, false);
      row["cmd"] = "untrusted browser display text";
      json app{{"name",row.at("name")},{"source","heroic"},{"uuid",flat ? flatpak_id : native_id}};
      // These are pre-upgrade rows from the legacy launcher, already in the saved library.
      app["detached"] = json::array({entry.command});
      app["heroic-install"] = game_library::heroic_install_name(entry.install);
      app["heroic-store"] = entry.store;
      app["heroic-runner"] = entry.runner;
      app["heroic-app-name"] = entry.app_name;
      const auto &target = app.at("detached").at(0).get_ref<const std::string &>();
      EXPECT_EQ(target, game_library::heroic_launch_command(entry.store, entry.app_name, entry.install));
      EXPECT_NE(target.find("heroic://launch?appName=" + entry.app_name + "&runner=legendary"), std::string::npos);
      EXPECT_EQ(target.find("flatpak run") != std::string::npos, flat);
      app["name"] = flat ? "My Flatpak name" : "My native name";
      app["catalog-region"] = "Player edit";
      existing.push_back(app);
    }
    const auto saved = json{{"apps",existing}}.dump(2);
    write_bytes(apps, saved);
    RecordProperty("stored_fixture_apps", saved);
    json phases = json::array();
    const auto check = [&](const std::string &phase, bool discovery) {
      const auto state = registry->snapshot();
      EXPECT_TRUE(state->visible(rows().at(0)));
      for (size_t i = 1; i < existing.size(); ++i) {
        const auto &row = existing.at(i);
        EXPECT_TRUE(state->visible(row));
        EXPECT_TRUE(state->visible_uuid(row.at("uuid")));
      }
      EXPECT_EQ(scan().size(), discovery && phase != "before" ? 2u : 0u);
      EXPECT_EQ(cat::read_bytes(apps, cat::max_state), saved);
      auto visible_ids = json::array();
      auto published = json::parse(cat::read_bytes(apps,cat::max_state));
      cat::project_apps(published,*state, [](const std::string &) { return cat::metadata_match {true, {}}; });
      for (const auto &row : published.at("apps")) visible_ids.push_back(row.at("uuid"));
      EXPECT_EQ(published.at("apps"),existing);
      phases.push_back({{"operation",phase},{"catalog_revision",state->revision},{"visible_uuids",visible_ids},
                        {"stored_apps_sha256",cat::digest(cat::read_bytes(apps,cat::max_state))}});

    };
    check("before", true);
    ASSERT_TRUE(request({{"action","list"}}).at("packages").empty());
    const auto result = bundled("heroic-epic");
    EXPECT_EQ(request({{"action","diagnose"},{"id","heroic-epic"}}).at("input_state"), "available");
    check("installed", true);
    json placeholder;
    const auto row = cat::heroic_row(before.front(), false);
    EXPECT_FALSE(prepare(placeholder, row, existing));
    auto stale = row;
    stale["app_name"] = "GoneAfterScan";
    EXPECT_THROW(prepare(placeholder, stale, existing), std::invalid_argument);
    change("disable","heroic-epic");
    check("disabled", false);
    EXPECT_THROW(prepare(placeholder, row, existing), std::invalid_argument);
    change("enable","heroic-epic");
    check("reenabled", true);
    auto incompatible = spec("heroic-epic");
    incompatible["api"] = 2;
    incompatible["version"] = "2.0.0";
    const auto path = fs::path(apps.string() + ".catalog-v1.json");
    const auto bytes = cat::read_bytes(path, cat::max_state);
    EXPECT_THROW(external(incompatible, "update"), std::invalid_argument);
    EXPECT_EQ(cat::read_bytes(path, cat::max_state), bytes);
    check("failed-update", true);
    change("remove","heroic-epic");
    check("uninstalled", false);
    registry = std::make_unique<cat::registry>(apps, assets);
    check("reopened-after-remove", false);
    bundled("heroic-epic");
    check("reinstalled", true);
    // A different library on the same host has independent grants and retains its legacy source.
    cat::registry second(root / "other-apps.json", assets);
    change("revoke","heroic-epic");
    check("revoked", false);
    EXPECT_TRUE(second.snapshot()->visible(existing.at(1)));
    EXPECT_TRUE(second.snapshot()->packages.empty());
    change("grant","heroic-epic");
    check("granted", true);
    RecordProperty("catalog_policy_observations", phases.dump());
  }

  TEST_F(Catalog, RequiresAReviewedGrantBeforeAnyLauncherReadAndRechecksImportIdentity) {
    seed_launcher();
    const auto folder = home/".local/share/Steam/steamapps";
    write_bytes(folder/"appmanifest_98765.acf",R"("AppState" { "appid" "98765" "title" "Player fixture" "installed" "yes" })");
    write_bytes(folder/"appmanifest_22222.acf",R"("AppState" { "appid" "22222" "title" "Ignored utility" "installed" "yes" })");
    write_bytes(home/".config/lutris/games/test.yml","slug: other\nname: Private control\n");
    json spec {{"api",1},{"kind","source"},{"id","recipe-test"},{"name","Local records"},{"publisher","Fixture"},
               {"version","1.0.0"},{"store","steam"},{"installations",{"native"}},
               {"recipe",{{"files","steam-appmanifests"},{"format","valve-kv1"},{"id_key","appid"},{"name_key","title"},
                          {"require_key","installed"},{"require_value","yes"},{"min_id",10},{"exclude_names_containing",{"Ignored"}}}}};
    int home_reads = 0;
    std::vector<fs::path> reads;
    const auto homes = [&] { ++home_reads; return std::vector<fs::path>{home}; };
    const auto observe = [&](const fs::path &p){ reads.push_back(p); };
    const auto scan = [&] { return cat::discover_sources(*registry->snapshot(),rows(),homes,observe); };
    EXPECT_TRUE(scan().at("steam_games").empty());
    auto bytes = spec.dump();
    EXPECT_THROW(install_spec({{"file",encode(bytes)}}),std::invalid_argument);
    external(spec,"install",false);
    EXPECT_TRUE(scan().at("steam_games").empty());
    EXPECT_EQ(home_reads,0);
    EXPECT_TRUE(reads.empty());
    change("grant","recipe-test");
    auto found = scan();
    ASSERT_EQ(found.at("steam_games").size(),1u);
    auto game = found.at("steam_games").at(0);
    EXPECT_EQ(game.at("name"),"Player fixture");
    EXPECT_EQ(game.at("appid"),"98765");
    for (const auto &path : reads) EXPECT_NE(path.string().find("steamapps"),std::string::npos);
    game["name"] = "Different from host";
    const auto import = [&] { return cat::prepare_import(*registry->snapshot(),json::array({game}),rows(),homes,
      [](auto &app,const auto &id) { app["steam-appid"] = id; },observe); };
    ASSERT_EQ(import().at(0).at("name"),"Player fixture");
    const auto confirmed = game.at("batch_review");
    game.erase("batch_review");
    EXPECT_THROW(import(),std::invalid_argument);
    game["batch_review"] = confirmed;
    change("revoke","recipe-test");
    change("grant","recipe-test");
    EXPECT_THROW(import(),std::invalid_argument);
    game = scan().at("steam_games").front();
    game["appid"] = "99999";
    EXPECT_THROW(import(),std::invalid_argument);
    change("revoke","recipe-test");
    reads.clear();
    EXPECT_THROW(import(),std::invalid_argument);
    EXPECT_TRUE(scan().at("steam_games").empty());
    EXPECT_TRUE(reads.empty());
  }

  TEST_F(Catalog, RestartsWithDeniedLutrisAlongsideGrantedHeroicAndRetainsBothInstallScopes) {
    seed_launcher();
    bundled("heroic-epic");
    const json lutris {{"api",1},{"id","lutris"},{"name","Local Lutris records"},{"publisher","Fixture"},{"version","1.0.0"},
      {"kind","source"},{"store","lutris"},{"installations",{"native","flatpak"}},
      {"recipe",{{"files","lutris-game-configs"},{"format","yaml-top-level-scalars"},{"id_key","slug"},
                 {"fallback_id_key","game_slug"},{"name_key","name"}}}};
    external(lutris,"install",false);
    const auto path = apps.string()+".catalog-v1.json";
    const auto bytes = cat::read_bytes(path,cat::max_state);
    registry = std::make_unique<cat::registry>(apps,root/"trusted-reference.json");
    ASSERT_TRUE(registry->snapshot()->error.empty());
    EXPECT_TRUE(registry->snapshot()->allows("epic","native"));
    EXPECT_FALSE(registry->snapshot()->allows("lutris","native"));
    EXPECT_EQ(cat::read_bytes(path,cat::max_state),bytes);
    write_bytes(home/".config/lutris/games/native.yml","name: Native title\nslug: native-title\n");
    write_bytes(home/".var/app/net.lutris.Lutris/config/lutris/games/flat.yml","name: Flatpak title\ngame_slug: flat-title\n");
    change("grant","lutris");
    auto scan = cat::discover_sources(*registry->snapshot(),rows(),[&] { return std::vector<fs::path>{home}; });
    ASSERT_EQ(scan.at("lutris_games").size(),2u);
    EXPECT_EQ(scan.at("heroic_games").size(),2u);
    const auto apps_to_add = cat::prepare_import(*registry->snapshot(),scan.at("lutris_games"),rows(),
      [&] { return std::vector<fs::path>{home}; },[](auto &,const auto &){});
    std::map<std::string,std::string> routes;
    for (const auto &app : apps_to_add) routes[cat::field_text(app,"lutris-install")] = app.at("detached").at(0);
    EXPECT_EQ(routes.at("native"),game_library::lutris_launch_command("native-title",install::native));
    EXPECT_EQ(routes.at("flatpak"),game_library::lutris_launch_command("flat-title",install::flatpak));
  }

  TEST_F(Catalog, UpgradingAnUnavailableStorePreservesSavedGamesWithoutGrantingDiscovery) {
    auto old = spec("heroic-epic");
    old["id"] = "previous-gog";
    old["store"] = "gog";
    const auto raw = old.dump();
    json sidecar {{"format",1},{"revision",7},{"packages",{{"previous-gog",{{"raw",raw},{"origin","file"},
      {"pin",cat::digest(raw)},{"enabled",true},{"granted",true}}}}},{"sources",{{"gog","previous-gog"}}},
      {"order",json::array()},{"matches",json::object()}};
    const auto saved = sidecar.dump();
    write_bytes(apps.string()+".catalog-v1.json",saved);
    registry = std::make_unique<cat::registry>(apps,root/"reference");
    json game {{"source","heroic"},{"heroic-store","gog"},{"heroic-app-name","ExistingGog"},{"heroic-install","native"}};
    EXPECT_TRUE(registry->snapshot()->visible(game));
    EXPECT_FALSE(registry->snapshot()->allows("gog","native"));
    EXPECT_EQ(request({{"action","list"}}).at("packages").at(0).at("state"),"incompatible");
    auto scan = cat::discover_sources(*registry->snapshot(),rows(),[&] { ++homes_requested;return std::vector<fs::path>{home}; });
    EXPECT_EQ(homes_requested,0);
    EXPECT_TRUE(scan.at("heroic_games").empty());
    EXPECT_EQ(cat::read_bytes(apps.string()+".catalog-v1.json",cat::max_state),saved);
    change("disable","previous-gog");
    EXPECT_TRUE(registry->snapshot()->visible(game));
    change("enable","previous-gog");
    EXPECT_TRUE(registry->snapshot()->visible(game));
  }

  TEST_F(Catalog, ComputesTrustFromExactBytesAndLimitsWhatEachInstallationCanRead) {
    auto p = spec("heroic-epic");
    auto list = request({{"action","list"}});
    EXPECT_TRUE(list.at("available").empty());
    EXPECT_EQ(homes_requested,0);
    EXPECT_THROW(request({{"action","inspect"},{"bundled","heroic-epic"}}),std::invalid_argument);
    const std::string reviewed = cat::read_bytes(assets / "heroic-epic.json", cat::max_package);
    EXPECT_EQ(request({{"action","inspect"},{"file",encode(reviewed)}}).at("candidate").at("trust"),"reviewed");
    EXPECT_EQ(request({{"action","inspect"},{"file",encode(p.dump())}}).at("candidate").at("trust"),"unreviewed");
    p["id"] = "native-epic";
    p["installations"] = {"native"};
    p["publisher"] = "Locally supplied";
    const auto raw = p.dump();
    EXPECT_THROW(request({{"action","inspect"},{"file",encode(raw)},{"pin",std::string(64, '0')}}), std::invalid_argument);
    EXPECT_EQ(request({{"action","inspect"},{"file",encode(raw)}}).at("candidate").at("trust"),"unreviewed");
    EXPECT_THROW(request({{"action","install"},{"id","native-epic"},{"revision",0},{"file",encode(raw)},
                          {"confirmed",std::string(64,'0')},{"grant",true}}), std::invalid_argument);
    auto denied = external(p, "install", false, cat::digest(raw)).at("packages").at(0);
    EXPECT_EQ(denied.at("trust"),"pinned");
    EXPECT_EQ(denied.at("origin"),"file");
    EXPECT_EQ(denied.at("state"),"denied");
    EXPECT_FALSE(denied.contains("input_state"));
    EXPECT_EQ(homes_requested,0);
    auto missing = change("grant","native-epic").at("packages").at(0);
    EXPECT_EQ(request({{"action","diagnose"},{"id","native-epic"}}).at("input_state"),"missing");
    seed_launcher();
    ASSERT_EQ(scan().size(),1u);
    EXPECT_EQ(scan().front().install, install::native);
    EXPECT_FALSE(registry->snapshot()->allows("gog","flatpak"));
    p["version"] = "1.1.0";
    p["installations"] = {"flatpak"};
    auto updated = external(p, "update", false).at("packages").at(0);
    EXPECT_EQ(updated.at("trust"),"pinned");
    EXPECT_EQ(updated.at("state"),"denied");
    EXPECT_TRUE(scan().empty());
    change("grant","native-epic");
    for (const auto &g : scan()) EXPECT_EQ(g.install, install::flatpak);
    EXPECT_FALSE(scan().empty());
    change("disable","native-epic");
    const int before = homes_requested;
    EXPECT_EQ(request({{"action","list"}}).at("packages").at(0).at("state"),"disabled");
    EXPECT_EQ(homes_requested,before);
    change("remove","native-epic");
    list = request({{"action","list"}});
    EXPECT_TRUE(list.at("packages").empty());
    EXPECT_TRUE(list.at("hidden_sources").empty());
  }

  TEST_F(Catalog, ReportsWhenTheOperatingSystemDeniesAccessToAnInstalledManifest) {
    const auto library = home / ".config/heroic/legendaryConfig/legendary/installed.json";
    write_bytes(library, "{}");
    fs::permissions(library,fs::perms::none);
    if (std::ifstream(library).good()) GTEST_SKIP() << "This account bypasses file permissions";
    auto packages = bundled("heroic-epic").at("packages");
    EXPECT_EQ(packages.at(0).at("state"),"enabled");
    EXPECT_EQ(request({{"action","diagnose"},{"id","heroic-epic"}}).at("input_state"),"denied");
    fs::permissions(library,fs::perms::owner_read | fs::perms::owner_write);
    EXPECT_EQ(request({{"action","diagnose"},{"id","heroic-epic"}}).at("input_state"),"available");
  }

  TEST_F(Catalog, RejectsUnsupportedCapabilitiesAndIsolatesFailedAndConcurrentUpdates) {
    auto tool = spec("library-summary");
    for (const auto key : {"command", "url", "plugin", "path", "trust"}) {
      auto unknown = tool;
      unknown[key] = "unused";
      EXPECT_THROW(external(unknown), std::invalid_argument);
    }
    write_bytes(home / ".local/share/applications/catalog-fixture.desktop", "[Desktop Entry]\nType=Application\nName=Desktop fixture\nDBusActivatable=true\n");
    write_bytes(home / ".local/share/applications/waydroid.example.fixture.desktop", "[Desktop Entry]\nType=Application\nName=Waydroid fixture\nX-WayDroid-Package=example.fixture\n");
    EXPECT_TRUE(scan().empty());
    auto source = spec("heroic-epic");
    for (const auto unsupported : {"waydroid","desktop"}) {
      source["store"] = unsupported;
      EXPECT_THROW(external(source), std::invalid_argument);
    }
    auto corrupt = spec("launcher-icons");
    auto image = cat::decode64(corrupt["records"][0]["images"]["icon"],cat::max_package);
    image[image.size()-13] ^= 1;
    corrupt["records"][0]["images"]["icon"] = encode(image);
    EXPECT_THROW(external(corrupt),std::invalid_argument);
    EXPECT_TRUE(registry->snapshot()->packages.empty());
    EXPECT_FALSE(fs::exists(apps.string() + ".catalog-v1.json"));
    EXPECT_THROW(cat::parse(R"({"id":"first","id":"second"})"), std::invalid_argument);
    bundled("library-summary");
    EXPECT_THROW(external(tool,"update"), std::invalid_argument);
    auto duplicate = spec("heroic-epic");
    bundled("heroic-epic");
    duplicate["id"] = "second-owner";
    EXPECT_THROW(external(duplicate), std::invalid_argument);
    const auto revision = registry->snapshot()->revision;
    std::atomic_int successes{0}, rejected{0};
    const auto revoke = [&] {
      try {
        registry->change({{"action","revoke"},{"id","library-summary"},{"revision",revision}});
        ++successes;
      } catch (const std::invalid_argument &) {
        ++rejected;
      }
    };
    { std::jthread a(revoke), b(revoke); }
    EXPECT_EQ(successes,1);
    EXPECT_EQ(rejected,1);
    EXPECT_EQ(registry->snapshot()->revision, revision + 1);
    cat::registry reread(apps, assets);
    EXPECT_FALSE(reread.snapshot()->packages.at("library-summary").granted);
  }

  TEST_F(Catalog, ToolCountsOnlyVisibleEntriesAndCannotReadAfterRevocation) {
    auto games = rows();
    games.push_back({{"source","heroic"},{"heroic-app-name","Example"},{"heroic-store","epic"},{"heroic-install","native"},{"name","Other"}});
    write_bytes(apps,json{{"apps",games}}.dump());
    bundled("heroic-epic");
    bundled("library-summary");
    const json run{{"action","run"},{"id","library-summary"}};
    auto result = request(run).at("result");
    EXPECT_EQ(result.at("total"),2);
    EXPECT_EQ(result.at("groups"),(json{{"manual",1},{"heroic",1}}));
    change("disable","heroic-epic");
    EXPECT_EQ(request(run).at("result").at("groups"),(json{{"manual",1},{"heroic",1}}));
    auto tool = spec("library-summary");
    tool["version"] = "1.0.1";
    tool["group_by"] = "game-category";
    external(tool,"update");
    EXPECT_EQ(request(run).at("result").at("groups"),(json{{"unclassified",2}}));
    change("revoke","library-summary");
    const int before = library_reads;
    EXPECT_THROW(request(run), std::invalid_argument);
    EXPECT_EQ(library_reads,before);
  }

  TEST_F(Catalog, ServesTheSelectedImageBytesAndRetainsPriorityCorrectionsAndStudioDecisions) {
    seed_launcher();
    bundled("heroic-epic");
    const auto scanned = scan();
    const auto game = std::find_if(scanned.begin(),scanned.end(),[](const auto &g){ return g.install == install::native; });
    ASSERT_NE(game,scanned.end());
    auto existing = rows();
    json imported{{"name",game->name},{"source","heroic"},{"uuid",native_id}};
    const auto review = cat::discover_sources(*registry->snapshot(),existing,[&]{ return std::vector<fs::path>{home}; }).at("heroic_games");
    const auto selected = std::find_if(review.begin(),review.end(),[&](const auto &row){return row.at("app_name") == game->app_name;});
    ASSERT_NE(selected,review.end());
    ASSERT_TRUE(prepare(imported,*selected,existing));
    // Two entries with the same display title must keep independent per-UUID choices.
    imported["name"] = "Local game";
    existing.push_back(imported);
    write_bytes(apps, json{{"apps",existing}}.dump());
    const auto pack = spec("launcher-icons");
    const auto icon_a = pack.at("records").at(0).at("images").at("icon").get<std::string>();
    const auto icon_b = pack.at("records").at(1).at("images").at("icon").get<std::string>();
    const auto a = cat::decode64(icon_a,cat::max_package), b = cat::decode64(icon_b,cat::max_package);
    const auto chosen_by_player = cat::decode64(pack.at("records").at(2).at("images").at("icon"),cat::max_package);
    ASSERT_NE(a,b);
    ASSERT_NE(a,chosen_by_player);
    ASSERT_NE(b,chosen_by_player);
    auto alternate = pack;
    alternate["id"] = "local-archive";
    alternate["records"] = json::array({
      {{"id","first"},{"title","Local game"},{"credit","First collection"},{"images",{{"hero",icon_a},{"poster",icon_b}}}},
      {{"id","corrected"},{"title","Right edition"},{"credit","Player correction"},{"images",{{"hero",icon_b}}}}
    });
    external(alternate);
    auto competing = alternate;
    competing["id"] = "other-archive";
    competing["records"][0]["credit"] = "Second collection";
    competing["records"][0]["images"]["hero"] = icon_b;
    external(competing);
    auto image = [&](const std::string &kind, const std::string &expected, const std::string &credit) {
      const auto m = manifest(native_id);
      const auto &row = m.at("assets").at(kind);
      ASSERT_EQ(row.at("url"),"/polaris/v1/games/" + native_id + "/artwork/" + kind);
      ASSERT_EQ(row.at("mime_type"),"image/png");
      EXPECT_EQ(row.at("credit"),credit);
      const auto *bytes = cat::packaged_bytes(*registry->snapshot(),m,kind);
      ASSERT_NE(bytes,nullptr);
      EXPECT_EQ(*bytes,expected);
    };
    image("hero",a,"First collection");
    RecordProperty("packaged_hero_base64",encode(*cat::packaged_bytes(*registry->snapshot(),manifest(native_id),"hero")));
    RecordProperty("packaged_manifest",manifest(native_id).dump());
    const auto first = manifest(native_id).at("revision");
    change("priority","other-archive");
    EXPECT_NE(first,manifest(native_id).at("revision"));
    image("hero",b,"Second collection");
    change("match","local-archive",{{"uuid",native_id},{"record","corrected"}});
    image("hero",b,"Player correction");
    change("match","local-archive",{{"uuid",native_id},{"record",""}});
    image("hero",b,"Second collection");
    change("disable","other-archive");
    image("hero",a,"First collection");
    const auto cache = [&](game_artwork::kind_e k, game_artwork::source_e s, const std::string &bytes) {
      auto path = game_artwork::cache_asset_path(root, native_id, k, s, ".png");
      ASSERT_TRUE(path.has_value());
      write_bytes(*path,bytes);
    };
    cache(game_artwork::kind_e::hero,game_artwork::source_e::steam,b);
    EXPECT_EQ(manifest(native_id).at("assets").at("hero").at("source"),"steam");
    change("match","local-archive",{{"uuid",native_id},{"record","corrected"}});
    image("hero",b,"Player correction");
    RecordProperty("corrected_hero_base64",encode(*cat::packaged_bytes(*registry->snapshot(),manifest(native_id),"hero")));
    RecordProperty("corrected_manifest",manifest(native_id).dump());
    cache(game_artwork::kind_e::hero,game_artwork::source_e::override,chosen_by_player);
    game_artwork::artwork_override_t manual{native_id,"steamgriddb","8","My Studio pick",std::nullopt,true,1};
    ASSERT_TRUE(game_artwork::save_artwork_override(root,manual));
    const auto original = *game_artwork::find_cached_asset(root,native_id,game_artwork::kind_e::hero);
    ASSERT_EQ(original.source,game_artwork::source_e::override);
    cache(game_artwork::kind_e::poster,game_artwork::source_e::local,b);
    for (int i=0; i<2; ++i) {
      (void) scan();
      const auto m = manifest(native_id);
      EXPECT_EQ(m.at("assets").at("hero").at("source"),"override");
      EXPECT_EQ(m.at("assets").at("poster").at("source"),"local");
      EXPECT_EQ(cat::packaged_bytes(*registry->snapshot(),m,"hero"),nullptr);
      EXPECT_EQ(cat::read_bytes(original.path,cat::max_package),chosen_by_player);
      EXPECT_EQ(game_artwork::load_artwork_override(root,native_id),manual);
      registry = std::make_unique<cat::registry>(apps,assets);
    }
    change("disable","heroic-epic");
    EXPECT_EQ(manifest(native_id).at("assets").at("hero").at("source"),"override");
    const auto preview = request({{"action","preview-hide"},{"id","heroic-epic"}});
    ASSERT_EQ(preview.at("games").size(),1u);
    change("hide","heroic-epic",{{"review",preview.at("review")}});
    EXPECT_THROW(manifest(native_id),std::invalid_argument);
    EXPECT_NE(cat::packaged_bytes(*registry->snapshot(),manifest(control_id),"hero"),nullptr);
    change("enable","heroic-epic");
    change("remove","heroic-epic");
    EXPECT_THROW(manifest(native_id),std::invalid_argument);
    change("undo-hide","heroic-epic");
    EXPECT_EQ(manifest(native_id).at("assets").at("hero").at("source"),"override");
    bundled("heroic-epic");
    EXPECT_EQ(cat::read_bytes(original.path,cat::max_package),chosen_by_player);
    const auto other_root = root / "second-profile";
    fs::create_directory(other_root);
    cat::registry other(other_root / "apps.json",assets);
    EXPECT_TRUE(cat::artwork_manifest(other_root,*other.snapshot(),native_id,"Local game",false).at("assets").empty());
    RecordProperty("unrelated_manifest",manifest(control_id).dump());
    RecordProperty("manual_image_readback",encode(cat::read_bytes(original.path,cat::max_package)));
    RecordProperty("manual_manifest",manifest(native_id).dump());
    ASSERT_TRUE(game_artwork::remove_downloaded_artwork(root,native_id));
    (void) scan();
    EXPECT_FALSE(manifest(native_id).at("assets").contains("hero"));
    EXPECT_EQ(manifest(native_id).at("assets").at("poster").at("source"),"local");
    registry = std::make_unique<cat::registry>(apps, assets);
    EXPECT_FALSE(manifest(native_id).at("assets").contains("hero"));
    RecordProperty("removed_manifest_after_restart",manifest(native_id).dump());
    ASSERT_TRUE(game_artwork::enable_automatic_artwork_lookup(root,native_id));
    image("hero",b,"Player correction");
  }

  TEST_F(Catalog, AlternateMetadataFillsOnlyEmptyFieldsAndCorrectionsRemainReversible) {
    auto pack = spec("launcher-icons");
    pack["id"] = "metadata-only";
    pack["records"] = json::array({
      {{"id","first"},{"title","Local game"},{"credit","Archive A"},
       {"metadata",{{"genres",{"Puzzle"}},{"tags",{"Local"}},{"region","World"},{"players","1–2"}}}},
      {{"id","other"},{"title","Related edition"},{"credit","Archive B"},{"metadata",{{"players","1"}}}}
    });
    auto app = rows().at(0);
    app["genres"] = {"My genre"};
    app["catalog-region"] = "";
    app["catalog-tags"] = {"My tag"};
    const auto saved = json{{"apps",json::array({app})}}.dump();
    write_bytes(apps, saved);
    external(pack);
    const auto fields = [&] { return request({{"action","artwork"},{"uuid",control_id}}).at("metadata"); };
    EXPECT_FALSE(fields().contains("genres"));
    EXPECT_FALSE(fields().contains("tags"));
    EXPECT_EQ(fields().at("region").at("value"),"World");
    EXPECT_EQ(fields().at("players").at("value"),"1–2");
    change("match","metadata-only",{{"uuid",control_id},{"record","other"}});
    EXPECT_EQ(fields().at("players").at("credit"),"Archive B");
    EXPECT_EQ(fields().at("players").at("value"),"1");
    change("match","metadata-only",{{"uuid",control_id},{"record",""}});
    EXPECT_EQ(fields().at("players").at("value"),"1–2");
    change("revoke","metadata-only");
    EXPECT_TRUE(fields().empty());
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),saved);
  }

  TEST_F(Catalog, OfficialEpicMetadataEnrichmentRespectsInstallationGrantsAndLeavesOfficialIdentityAlone) {
    const json game{{"installationId","install1"},{"namespace","sandbox"},{"itemId","catalog"},{"artifactId","Artifact"},
                    {"dir","/fixture/Official game"},{"platform","Windows"},{"launchExecutable","bin/Game.exe"},
                    {"complete",true},{"version","1"}};
    write_bytes(home / ".local/share/com.epicgames.eglv2/installations.jsonl", "{\"version\":1,\"entries\":0}\n" + game.dump() + "\n");
    const auto entry = [](const std::string &title) {
      return json{{"app_name","Artifact"},{"metadata",{{"namespace","sandbox"},{"id","catalog"},{"title",title}}}}.dump();
    };
    write_bytes(home / ".config/heroic/legendaryConfig/legendary/metadata/Artifact.json",entry("Native catalog title"));
    write_bytes(home / ".var/app/com.heroicgameslauncher.hgl/config/heroic/legendaryConfig/legendary/metadata/Artifact.json",entry("Flatpak catalog title"));
    auto snapshot = epic_library::scan({home},{false,false});
    ASSERT_EQ(snapshot.games.size(),1u);
    const auto id = snapshot.games.front().identity;
    const auto actual = [&](bool native, bool flatpak) { return epic_library::scan({home},{native,flatpak}).games.at(0); };
    EXPECT_EQ(actual(true,false).name,"Native catalog title");
    EXPECT_EQ(actual(false,true).name,"Flatpak catalog title");
    EXPECT_EQ(actual(false,false).identity,id);
    EXPECT_NE(actual(false,false).name,"Flatpak catalog title");
    auto pkg = spec("heroic-epic");
    pkg["installations"] = {"native"};
    external(pkg);
    auto policy = registry->snapshot();
    EXPECT_EQ(actual(policy->allows("epic","native"),policy->allows("epic","flatpak")).name,"Native catalog title");
    change("revoke","heroic-epic");
    policy = registry->snapshot();
    EXPECT_EQ(actual(policy->allows("epic","native"),policy->allows("epic","flatpak")).identity,id);
    EXPECT_TRUE(policy->visible_uuid(native_id));
  }

  TEST_F(Catalog, UpgradesOldVisibilityToExactSavedIdentitiesWithoutChangingOrCrossingProfiles) {
    const auto manual = rows().front();
    const json legacy = {{"uuid",native_id},{"name",manual.at("name")},{"source","heroic"},{"heroic-store","epic"},
      {"heroic-app-name","SavedName"},{"heroic-install","native"},{"image-path","manual-art.png"}};
    auto tree = json{{"apps",json::array({legacy,manual})}};
    write_bytes(apps,tree.dump());
    const auto raw = cat::read_bytes(assets/"heroic-epic.json",cat::max_package);
    const json old = {{"format",1},{"revision",8},{"packages",{{"heroic-epic",{
      {"raw",raw},{"origin","file"},{"pin",""},{"enabled",false},{"granted",true}}}}},
      {"sources",{{"epic","heroic-epic"}}},{"order",json::array()},{"matches",json::object()}};
    const fs::path sidecar = apps.string()+".catalog-v1.json";
    write_bytes(sidecar,old.dump());
    registry = std::make_unique<cat::registry>(apps,assets);
    EXPECT_EQ(cat::read_bytes(sidecar,cat::max_state),old.dump());
    EXPECT_EQ(registry->snapshot()->hidden.at("heroic-epic"),std::set<std::string>{native_id});
    cat::registry other(root/"second"/"apps.json",assets);
    EXPECT_TRUE(other.snapshot()->visible(legacy));
    EXPECT_TRUE(other.snapshot()->hidden.empty());
    change("enable","heroic-epic");
    change("remove","heroic-epic");
    registry = std::make_unique<cat::registry>(apps,assets);
    EXPECT_FALSE(registry->snapshot()->visible(legacy));
    EXPECT_TRUE(registry->snapshot()->visible(manual));
    auto unrelated = legacy;
    unrelated["uuid"] = flatpak_id;
    EXPECT_TRUE(registry->snapshot()->visible(unrelated));
    EXPECT_EQ(cat::parse(cat::read_bytes(sidecar,cat::max_state)).at("format"),2);
    change("undo-hide","heroic-epic");
    EXPECT_TRUE(registry->snapshot()->visible(legacy));
    EXPECT_EQ(cat::read_bytes(apps,cat::max_state),tree.dump());
  }

  TEST_F(Catalog, ReviewedLinkBindsOneSavedUuidAndRefusesStaleOrAmbiguousMatches) {
    seed_launcher();
    bundled("heroic-epic");
    auto entry = json{{"source","heroic"},{"heroic-store","epic"},{"heroic-app-name","CatalogNative"},
      {"uuid",native_id},{"name","Edited name"},{"detached",{"my-existing-route"}},{"image-path","my-art"}};
    auto tree = json{{"apps",json::array({entry,rows().front()})}};
    const auto policy = registry->snapshot();
    auto homes = [&]{return std::vector<fs::path>{home};};
    auto review = [&] {
      auto records = cat::review_source(*policy,"heroic-epic",tree.at("apps"),homes).at("records");
      for (const auto &record : records) if (record.at("record_id") == "heroic:epic:CatalogNative") return record;
      return json(nullptr);
    };
    auto proposal = review();
    ASSERT_EQ(proposal.at("decision"),"link");
    auto body = json{{"action","link"},{"id","heroic-epic"},{"record_id",proposal.at("record_id")},
      {"revision",policy->revision},{"review",proposal.at("review")}};
    auto apply = [&] { return cat::confirm_source(*policy,body,tree,homes,[](auto &,const auto &){},[](auto &,auto &){FAIL();}); };
    tree["apps"][0]["name"]="Changed after review";
    EXPECT_THROW(apply(),std::invalid_argument);
    tree["apps"][0]=entry;
    auto duplicate=entry;
    duplicate["uuid"]=flatpak_id;
    tree["apps"].push_back(duplicate);
    EXPECT_EQ(review().at("decision"),"unavailable");
    EXPECT_THROW(apply(),std::invalid_argument);
    tree["apps"].erase(2);
    EXPECT_EQ(apply().at("uuid"),native_id);
    auto expected=entry;
    expected["catalog-source-id"]="heroic-epic";
    expected["catalog-record-id"]=body.at("record_id");
    EXPECT_EQ(tree.at("apps").front(),expected);
    EXPECT_EQ(review().at("decision"),"linked");
    auto edit=entry;
    edit["catalog-source-id"]="forged";
    cat::preserve_source_identity(edit,tree.at("apps"));
    EXPECT_EQ(edit,expected);
    edit["uuid"]=control_id;
    cat::preserve_source_identity(edit,tree.at("apps"));
    EXPECT_FALSE(edit.contains("catalog-source-id"));
  }

  TEST_F(Catalog, OrdinaryEditorRetainsReviewedHeroicPlatformOnlyForTheSameGameAndInstallation) {
    const json original = {{"uuid",native_id},{"source","heroic"},{"heroic-app-name","Artifact"},{"heroic-store","epic"},
                           {"heroic-runner","legendary"},{"heroic-install","native"},{"heroic-platform","windows"}};
    const auto saved = json::array({original});
    auto edit = original;
    edit.erase("heroic-platform");  // Older editor omits this host-owned field.
    edit["name"] = "Player edit";
    cat::preserve_source_identity(edit,saved);
    EXPECT_EQ(edit.at("heroic-platform"),"windows");
    EXPECT_EQ(edit.at("name"),"Player edit");
    for (const auto key : {"uuid","source","heroic-app-name","heroic-store","heroic-runner","heroic-install"}) {
      SCOPED_TRACE(key);
      auto retargeted = edit;
      retargeted[key] = "changed";
      retargeted["heroic-platform"] = "linux";
      cat::preserve_source_identity(retargeted,saved);
      EXPECT_FALSE(retargeted.contains("heroic-platform"));
    }
  }

  TEST_F(Catalog, PortableContractRejectsInvalidDocumentsBeforeReturningAnyRows) {
    const json spec = {{"api",2},{"id","workshop-shelf"},{"kind","source"},{"name","Workshop shelf"},
      {"publisher","Kit example"},{"version","1.0.0"},{"input",{{"capability","json-object-values"},{"id_key","edition"},{"title_key","caption"}}},
      {"launch",{{"action","desktop-id"},{"target_key","application"}}}};
    for (const char *field : {"path","shell","url"}) {
      auto bad=spec; bad["launch"][field]="extra";
      EXPECT_THROW(external(bad),std::invalid_argument);
    }
    external(spec,"install",false);
    const auto discover=[&] {return request({{"action","discover"},{"id","workshop-shelf"}});};
    EXPECT_THROW(discover(),std::invalid_argument);
    change("grant","workshop-shelf");
    const auto input=root/"catalog-inputs/workshop-shelf/records.json";
    const auto approvals=root/"catalog-approved-targets.json";
    write_bytes(approvals,R"({"workshop-shelf":["org.example.One.desktop"]})");
    const json ok = {{"edition","A"},{"caption","Title"},{"application","org.example.One.desktop"}};
    const json clean={{"A",ok}};
    const auto verify_bad=[&](json bad) {
      write_bytes(input,bad.dump());
      EXPECT_ANY_THROW(discover());
      EXPECT_EQ(rows().size(),1u);
    };
    for (const json &field : std::vector<json>{json::array({1}),2.3,2147483648LL,std::string(257,'a')}) {
      auto bad=clean;bad["A"]["extra"]=field;verify_bad(bad);
    }
    for (const auto &value : {"-flag.desktop","../org.example.One.desktop","org.example.One.desktop /tmp","org..One.desktop"}) {
      auto bad=clean;bad["A"]["application"]=value;verify_bad(bad);
    }
    auto bad=clean;bad["A"]["caption"]="a\u200f";verify_bad(bad);
    bad=clean;bad["B"]=ok;verify_bad(bad);
    write_bytes(input,clean.dump());
    EXPECT_EQ(discover().at("records").size(),1u);
    EXPECT_EQ(homes_requested,0);
    const auto second_file=root/"second.json";
    write_bytes(second_file,json{{"apps",rows()}}.dump());
    cat::registry second(second_file,assets);
    auto install= json{{"action","install"},{"id","workshop-shelf"},{"file",encode(spec.dump())},{"confirmed",cat::digest(spec.dump())},
      {"pin",cat::digest(spec.dump())},{"revision",0}};
    second.change(install);
    second.change({{"action","grant"},{"id","workshop-shelf"},{"revision",1}});
    const auto second_policy=second.snapshot();
    EXPECT_NE(second_policy->profile,registry->snapshot()->profile);
    std::vector<fs::path> reads;
    EXPECT_ANY_THROW(cat::review_source(*second_policy,"workshop-shelf",rows(),[&]{return std::vector<fs::path>{home};},
      [&](const auto &path){reads.push_back(path);}));
    ASSERT_EQ(reads.size(),1u);
    EXPECT_EQ(reads.front(),fs::path(second_file.string()+".catalog-profile")/"catalog-approved-targets.json");
    write_bytes(approvals,R"({"workshop-shelf":["org.example.Other.desktop"]})");
    EXPECT_TRUE(discover().at("records").empty());
    write_bytes(approvals,R"({"workshop-shelf":["org.example.One.desktop","org.example.One.desktop"]})");
    EXPECT_THROW(discover(),std::invalid_argument);
  }

  TEST_F(Catalog, SteamAndLutrisKeepTheirOwnInstalledMetadataAndNativeOrFlatpakRoute) {
    const auto acf = home / "Steam/steamapps/appmanifest_123456.acf";
    write_bytes(acf, "\"AppState\"\n{\n\"appid\" \"123456\"\n\"name\" \"Steam control\"\n\"StateFlags\" \"4\"\n}\n");
    const auto fields = game_library::read_steam_manifest(acf);
    EXPECT_EQ(fields.at("appid"),"123456");
    EXPECT_EQ(fields.at("name"),"Steam control");
    EXPECT_EQ(fields.at("StateFlags"),"4");
    const auto dirs = game_library::lutris_game_config_dirs({home});
    ASSERT_FALSE(dirs.empty());
    for (const auto &dir : dirs) {
      const bool flat = game_library::path_is_under_flatpak_app(dir,"net.lutris.Lutris");
      write_bytes(dir / "portable.yml", std::string("name: Local Lutris\nslug: ") + (flat ? "flat-game" : "native-game") + "\nrunner: wine\n");
    }
    const auto games = game_library::scan_lutris_games(dirs);
    ASSERT_EQ(games.size(),2u);
    for (const auto &game : games) EXPECT_EQ(game.command.find("flatpak") != std::string::npos,game.slug == "flat-game");
    bundled("heroic-epic");
    change("disable","heroic-epic");
    EXPECT_EQ(game_library::read_steam_manifest(acf),fields);
    EXPECT_EQ(game_library::scan_lutris_games(dirs).size(),2u);
  }
  TEST(CatalogSchema, SteamGridDBUsesOnlyTheVersionThreeArtworkContract) {
    // Exact bytes from the API 3 producer, including the trailing newline.
    const std::string raw = R"({
  "api": 3,
  "id": "steamgriddb",
  "kind": "artwork",
  "name": "SteamGridDB",
  "publisher": "Polaris",
  "version": "1.0.0",
  "provider": "steamgriddb",
  "permissions": ["lookup-selected-game", "read-provider-artwork"],
  "roles": ["poster", "hero", "logo", "icon"]
}
)";
    const std::string pin = "4038f5a5b7b43f73dd20cbc0ca2fda11de70ccddc63518bd6c6c33f4b56441bf";
    ASSERT_EQ(raw.size(), 276U);
    ASSERT_EQ(cat::digest(raw), pin);
    const auto installed = cat::inspect(raw, "file", pin);
    EXPECT_TRUE(installed.info.at("compatible").get<bool>());
    EXPECT_FALSE(installed.granted);
    for (const json &change : {json{{"provider","other"}}, json{{"permissions",{"read-provider-artwork"}}},
                               json{{"roles",{"icon","logo","hero","poster"}}}, json{{"endpoint","custom"}},
                               json{{"api",2}}, json{{"kind","source"}}}) {
      auto invalid = cat::parse(raw);
      invalid.update(change);
      const auto bytes = invalid.dump();
      EXPECT_THROW(cat::inspect(bytes,"file",cat::digest(bytes)), std::exception);
    }
  }
} // namespace
