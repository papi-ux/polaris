// Single catalog request against an explicitly seeded directory. No listener,
// account lookup, device, or launcher is needed to exercise the console adapter.
#include "library_catalog_api.h"
#include "library_catalog_community.h"
#include "library_catalog_repository_http.h"
#include "library_catalog_discovery.h"
#include "library_catalog_native_art.h"
#include "utility.h"
#include "uuid.h"
#include "process_app_identity.h"
#include <iostream>

int main(int argc, char **argv) {
  namespace cat = library_catalog;
  namespace fs = std::filesystem;
  using json = nlohmann::json;
#ifdef __linux__
  if (argc == 3 && std::string_view(argv[1]) == "--eden-host-command") {
    std::cout << cat::eden_host_command(argv[2]) << '\n';
    return 0;
  }
  if (argc == 3 && std::string_view(argv[1]) == "--catalog-local-game") return cat::local_games::dispatch(argv[2]);
  if (argc == 3 && std::string_view(argv[1]) == "--catalog-eden") return cat::run_saved_eden(argv[2]);
#endif
  if (argc != 2) return 2;
  const fs::path root = fs::path(argv[1]);
  if (!root.is_absolute() || !fs::is_regular_file(root / "apps.json")) return 2;
  std::ostream reply(std::cout.rdbuf());
  struct output_guard {
    std::streambuf *original = std::cout.rdbuf(std::cerr.rdbuf());
    ~output_guard() { std::cout.rdbuf(original); }
  } diagnostics;
  try {
    std::string input((std::istreambuf_iterator<char>(std::cin)), {});
    cat::require(input.size() <= cat::max_request, "Oversized request");
    auto body = cat::parse(input);
    // Tests can supply a copy of the host's immutable installed assets. No product request selects this path.
    const char *included = std::getenv("POLARIS_TEST_INCLUDED_ASSETS");
    cat::registry registry(root / "apps.json", root / "apps.json.repository-v1.json", included ? included : "");
    auto rows = [&] { return json::parse(cat::read_bytes(root / "apps.json", cat::max_state)).at("apps"); };
    const auto homes = [&] { return std::vector<fs::path>{root / "launcher-home"}; };
    json accesses = json::array();
    const auto observe = [&](const fs::path &path) { accesses.push_back(path.lexically_relative(root).generic_string()); };
    json result;
    if (cat::community::remote_action(body)) {
      result = cat::community::prepare(registry,body,[](const std::string &url,size_t limit) {
        return cat::community::get_https(url,limit,{},std::getenv("POLARIS_TEST_REPOSITORY_CA"));
      })();
    } else if (body.at("action") == "fixture-new-install" && included) {
      registry.initialize_fresh_library();
      result = registry.listing(*registry.snapshot());
    } else if (body.at("action") == "scan") {
      result = cat::discover_sources(*registry.snapshot(),rows(),homes,observe);
      result["fixture_launcher_access"] = accesses;
    } else if (body.at("action") == "prepare-import") {
      result["additions"] = cat::prepare_import(*registry.snapshot(),body.at("games"),rows(),homes,
        [](auto &app, const std::string &id){ app["detached"] = json::array({"setsid steam steam://rungameid/" + id}); },observe);
      result["fixture_launcher_access"] = accesses;
    } else if (body.at("action") == "link" || body.at("action") == "confirm-import") {
      auto tree = cat::parse(cat::read_bytes(root/"apps.json",cat::max_state));
      cat::reviewed_art_homes art_homes;
      json fresh_app;
      result = cat::confirm_source(*registry.snapshot(),body,tree,homes,
        [](auto &app,const std::string &id) { app["detached"] = json::array({"setsid steam steam://rungameid/" + id}); },
        [&](auto &library,auto &app) {
          app["uuid"] = uuid_util::uuid_t::generate().string();
          app["launch-as"] = "host_default";
          library.at("apps").push_back(app);
          fresh_app=app;
        },observe,&art_homes);
      cat::atomic_write(root/"apps.json",tree.dump(4));
      if (!fresh_app.is_null()) {
        auto budget=cat::native_art::import_byte_budget;
        result["native_artwork"]=cat::native_art::copy_for_import(*registry.snapshot(),fresh_app,art_homes,root,budget,observe);
      }
    } else if (body.at("action") == "save-manual") {
      auto tree = cat::parse(cat::read_bytes(root/"apps.json",cat::max_state));
      auto app = body.at("app");
      cat::require(cat::field_text(app,"uuid").empty() && !cat::field_text(app,"name").empty(), "Expected a new manual fixture entry");
      cat::preserve_source_identity(app,tree.at("apps"));
      app["uuid"] = uuid_util::uuid_t::generate().string();
      tree.at("apps").push_back(app);
      cat::atomic_write(root/"apps.json",tree.dump(4));
      result["uuid"] = app.at("uuid");
#ifdef CATALOG_HOST_IDENTITY
    } else if (body.at("action") == "targets") {
      std::set<std::string> used;
      json targets = json::object();
      int index = 0;
      auto policy = registry.snapshot();
      for (const auto &app : rows()) {
        const auto [primary,alternate] = proc::calculate_app_id(cat::field_text(app,"name"),cat::field_text(app,"image-path"),index++);
        const auto number = used.contains(primary) ? alternate : primary;
        cat::require(used.insert(number).second, "Ambiguous numeric launch ID");
        if (policy->visible(app)) targets[cat::field_text(app,"uuid")] = number;
      }
      result["targets"] = targets;
#endif
    } else if (body.at("action") == "published") {
      result = {{"apps",rows()}};
      // The fixture publishes its seeded rows as games, as in the find_entry adapter below.
      cat::project_apps(result,*registry.snapshot(), [](const std::string &) { return cat::metadata_match {true, {}}; });
    } else result = cat::request(registry, body, root, rows, [&](const std::string &uuid) -> std::optional<cat::library_entry> {
      const auto policy = registry.snapshot();
      for (const auto &row : rows()) {
        if (row.at("uuid") == uuid && policy->visible(row))
          return cat::library_entry {uuid, row.at("name").get<std::string>(), false, cat::saved_metadata(row)};
      }
      return {};
    },homes,observe);
    result["fixture_launcher_access"] = accesses;
    result["status"] = true;
    reply << result.dump() << '\n';
  } catch (const std::exception &e) {
    reply << json{{"status", false}, {"error", e.what()}}.dump() << '\n';
  }
}
