/** @file Shared HTTPS fixture for the registered Library source routes. */
#pragma once

#include "src/config.h"
#include "src/confighttp.h"
#include "src/crypto.h"
#include "src/file_handler.h"
#include "src/library_catalog.h"
#include "src/private_state_file.h"
#include "src/process.h"
#include "src/utility.h"
#include "src/uuid.h"

#include <Simple-Web-Server/client_https.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <filesystem>
#include <future>
#include <thread>

namespace confighttp {
  void with_web_session_for_tests(const std::filesystem::path &, const std::string &,
                                  const std::function<void(const std::string &)> &);
}

namespace library_route_test {
  namespace fs = std::filesystem;
  using json = nlohmann::json;
  using client_t = SimpleWeb::Client<SimpleWeb::HTTPS>;

  inline constexpr char selected_uuid[] = "337ba762-81ad-421f-93f2-3f6708322fc1";
  inline constexpr char other_uuid[] = "b7dc5289-5a23-478f-8561-c5384dbaf315";
  inline constexpr char csrf[] = "fixture-source-route";
  inline constexpr char steam_pin[] = "fde2ddf3d2796a2fe7cd834227fba23ffff9d78eddffc5cc574c0600c113124f";

  struct response_t {
    int code;
    json body;
  };

  struct session_t {
    client_t &client;
    const std::string &cookie;
    const std::string &token;

    response_t request(const std::string &method, const std::string &path, const json &body = nullptr,
                       bool signed_in = true, bool include_csrf = true) const {
      SimpleWeb::CaseInsensitiveMultimap headers {{"Content-Type", "application/json"}};
      if (signed_in) headers.emplace("Cookie", "auth=" + cookie);
      if (include_csrf) headers.emplace("X-CSRF-Token", token);
      const auto reply = client.request(method, path, body.is_null() ? "" : body.dump(), headers);
      return {std::stoi(reply->status_code), json::parse(reply->content.string())};
    }

    response_t catalog(const json &body) const {
      return request("POST", "/api/library/catalog", body);
    }
  };

  inline void with_source_routes(const fs::path &root, const std::string &cookie, const std::string &token,
                                 const std::function<void(const session_t &)> &check) {
    using listener = std::pair<unsigned short, std::function<void()>>;
    std::promise<listener> ready;
    auto address = ready.get_future();
    std::jthread server([&] {
      try {
        confighttp::run_library_source_routes_for_tests((root / "cert.pem").string(), (root / "key.pem").string(), root,
          [&](unsigned short port, std::function<void()> stop) { ready.set_value({port, std::move(stop)}); });
      } catch (...) {
        try { ready.set_exception(std::current_exception()); } catch (const std::future_error &) {}
      }
    });
    const auto [port, stop] = address.get();
    auto cleanup = util::fail_guard([&] { stop(); server.join(); });
    client_t client("localhost:" + std::to_string(port), true, "", "", (root / "cert.pem").string());
    client.config.timeout = 5;
    check({client, cookie, token});
  }

  // Use the retained API-1 package through its normal exact-byte install and separate grant.
  // Both registration and final import use the same private home through the production routes.
  inline void review_steam(const fs::path &root, const session_t &s, json &reviewed) {
    const auto steamapps = root / ".local/share/Steam/steamapps";
    fs::create_directories(steamapps);
    for (const auto &[id, name] : {std::pair {"173521", "Fixture"}, std::pair {"173522", "Second Fixture"}}) {
      const std::string manifest = std::string("\"AppState\"\n{\n  \"appid\" \"") + id +
        "\"\n  \"name\" \"" + name + "\"\n  \"StateFlags\" \"4\"\n}\n";
      ASSERT_TRUE(private_state_file::write_atomic(steamapps / ("appmanifest_" + std::string(id) + ".acf"), manifest));
    }
    const auto file = fs::path(POLARIS_SOURCE_DIR) / "tests/catalog/fixtures/packages/steam.json";
    const auto bytes = file_handler::read_file(file.string().c_str());
    ASSERT_EQ(bytes.size(), 477u);
    std::string encoded(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int length = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(encoded.data()),
      reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()));
    ASSERT_GT(length, 0);
    encoded.resize(static_cast<std::size_t>(length));
    const auto initial = s.catalog({{"action", "list"}});
    ASSERT_EQ(initial.code, 200) << initial.body;
    const auto installed = s.catalog({{"action", "install"}, {"id", "steam"}, {"file", encoded},
      {"confirmed", steam_pin}, {"pin", steam_pin}, {"grant", false}, {"revision", initial.body.at("revision")}});
    ASSERT_EQ(installed.code, 200) << installed.body;
    EXPECT_TRUE(s.request("GET", "/api/games/scan").body.at("steam_games").empty());
    const auto granted = s.catalog({{"action", "grant"}, {"id", "steam"}, {"revision", installed.body.at("revision")}});
    ASSERT_EQ(granted.code, 200) << granted.body;
    const auto scan = s.request("GET", "/api/games/scan");
    ASSERT_EQ(scan.code, 200) << scan.body;
    reviewed = scan.body.at("steam_games");
    ASSERT_EQ(reviewed.size(), 2u) << reviewed;
    for (const auto &game : reviewed) {
      EXPECT_EQ(game.at("source_id"), "steam");
      EXPECT_FALSE(game.at("already_imported").get<bool>());
      EXPECT_FALSE(game.at("batch_review").get<std::string>().empty());
    }
  }

  class LibrarySourceRoutes: public ::testing::Test {
  protected:
    fs::path root = fs::temp_directory_path() / ("polaris-source-routes-" + uuid_util::uuid_t::generate().string());
    fs::path apps = root / "apps.json";
    fs::path sidecar = root / "apps.json.catalog-v1.json";
    const std::string old_apps = config::stream.file_apps;
    const decltype(config::sunshine) old_config = config::sunshine;
    proc::proc_t previous_library {proc::proc.get_env(), proc::proc.get_apps(library_catalog::state {})};
    const json initial_rows = json::array({
      {{"uuid", selected_uuid}, {"name", "Saved game"}, {"source", "heroic"}, {"catalog-region", "Player Shelf"},
       {"heroic-app-name", "Fixture"}, {"heroic-runner", "legendary"}, {"heroic-store", "epic"},
       {"heroic-install", "native"}, {"detached", {"heroic heroic://launch/legendary/Fixture"}},
       {"image-path", "player-poster.png"}},
      {{"uuid", other_uuid}, {"name", "Saved game"}, {"source", "manual"}, {"cmd", "manual-fixture"}, {"image-path", "other-poster.png"}}
    });
    const std::string before = json({{"env", json::object()}, {"apps", initial_rows}}).dump(2);

    void SetUp() override {
      ASSERT_TRUE(fs::create_directory(root));
      fs::permissions(root, fs::perms::owner_all);
      config::sunshine.username = "source-route-owner";
      config::sunshine.config_file = (root / "polaris.conf").string();
      config::stream.file_apps = apps.string();
      ASSERT_TRUE(private_state_file::write_atomic(apps, before));
      auto creds = crypto::gen_creds("localhost", 2048);
      ASSERT_TRUE(private_state_file::write_atomic(root / "cert.pem", creds.x509));
      ASSERT_TRUE(private_state_file::write_atomic(root / "key.pem", creds.pkey));
    }

    void TearDown() override {
      config::stream.file_apps = old_apps;
      config::sunshine = old_config;
      proc::proc.reload_configuration(std::move(previous_library));
      std::error_code ec;
      fs::permissions(apps, fs::perms::owner_write, fs::perm_options::add, ec);
      fs::remove_all(root, ec);
    }

    static std::string bytes(const fs::path &path) {
      return file_handler::read_file(path.string().c_str());
    }

    void serve(const std::function<void(const session_t &)> &check) {
      confighttp::with_web_session_for_tests(root / "sessions.json", csrf, [&](const std::string &cookie) {
        with_source_routes(root, cookie, csrf, check);
      });
    }
  };

  inline void expect_unavailable(const response_t &reply) {
    ASSERT_EQ(reply.code, 409) << reply.body;
    EXPECT_EQ(reply.body.at("status"), false);
    EXPECT_EQ(reply.body.at("code"), "source_unavailable");
  }
}  // namespace library_route_test
