// Private native replay of the production catalog adapter, token checks and disk writer.
// No listener or login. The normal HTTP handler owns authentication and the asynchronous worker.
#include "steamgriddb_offline_transport.h"
#include <iostream>

namespace cat = library_catalog;
namespace online = cat::online;
namespace fs = std::filesystem;
using cat::json;

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const fs::path profile = fs::path(argv[1]);
  const auto apps = profile / "apps.json";
  if (!profile.is_absolute() || !fs::is_regular_file(apps)) return 2;
  online::choices tokens;
  for (std::string line; std::getline(std::cin,line);) {
    try {
      cat::require(line.size() <= cat::max_request, "Oversized fixture request");
      const auto body = cat::parse(line);
      cat::registry registry(apps,profile / "apps.json.repository-v1.json");
      const auto rows = [&] { return cat::parse(cat::read_bytes(apps,cat::max_state)).at("apps"); };
      const auto find = [&](const cat::state &state,const std::string &uuid) -> std::optional<cat::library_entry> {
        for (const auto &row : rows()) {
          if (row.at("uuid") == uuid && state.visible(row))
            return cat::library_entry{uuid,row.at("name"),false,cat::saved_metadata(row),std::nullopt,
                                      !row.value("image-path","").empty() && row.value("image-path","") != "box.png"};
        }
        return {};
      };
      json reply;
      if (online::handles(body)) {
        const std::string uuid = body.at("uuid");
        const auto checked = [&](bool writing,auto use) {
          // Another fixture process may revoke permission while the transport is pending.
          cat::registry restored(apps,profile/"apps.json.repository-v1.json");
          const auto state = restored.snapshot();
          const auto game = find(*state,uuid);
          const auto action = [&] {
            const auto current = online::authorize(*state,body,profile,apps,game);
            return use(current,*state,*game);
          };
          if (writing) {
            auto lock = game_artwork::acquire_artwork_cache_write_lock();
            return action();
          }
          auto lock = game_artwork::acquire_artwork_override_read_lock();
          return action();
        };
        const auto start = checked(false,[](const auto &ctx,const auto &,const auto &) { return ctx; });
        const auto still_allowed = [&] {
          checked(false,[&](const auto &ctx,const auto &,const auto &) {
            cat::require(ctx.scope == start.scope && cat::offline_artwork::configured(),"Provider access changed.");
          });
        };
        auto result = online::prepare(tokens,start,body,cat::offline_artwork::configured(),
                                      cat::offline_artwork::transport(),still_allowed);
        reply = checked(result.writes_media(),[&](const auto &current,const auto &state,const auto &game) {
          return online::finish(result,start,current,state,game,profile,cat::offline_artwork::configured());
        });
      } else {
        reply = cat::request(registry,body,profile,rows,
          [&](const std::string &uuid) {return find(*registry.snapshot(),uuid);},
          [&] {return std::vector<fs::path>{profile/"unused-home"};});
        if (body.at("action") == "media")
          for (auto &p : reply.at("online_providers")) p["configured"] = cat::offline_artwork::configured();
      }
      reply["status"] = true;
      std::cout << reply.dump() << std::endl;
    } catch (const std::exception &e) {
      std::cout << json{{"status",false},{"error",e.what()}}.dump() << std::endl;
    }
  }
}
