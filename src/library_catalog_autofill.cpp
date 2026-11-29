#include "library_catalog_autofill.h"

#include "library_catalog_artwork_retry.h"
#include "library_catalog_host.h"
#include "platform/common.h"
#include "library_catalog_libretro_http.h"
#include "library_catalog_online.h"
#include "library_catalog_posters.h"

#include <chrono>

namespace library_catalog::autofill {
  namespace {
    using namespace std::chrono_literals;
    namespace providers = game_artwork::providers;
    using kind = game_artwork::kind_e;

    bool capable(const package &p) {
      return p.info.at("api") == 13 && (p.info.value("provider","") == "steamgriddb" ||
                                        p.info.value("import_source","") == "libretro");
    }

    bool ready(const package &p, bool key) {
      return p.active() && (p.info.value("provider","") != "steamgriddb" || key);
    }

    void pending(unsigned count) {
      auto &e = events();
      std::lock_guard lock(e.mutex);
      e.pending = count;
    }

    struct changed {};
    struct unavailable { std::chrono::seconds delay; };
    struct binding {
      uint64_t id;
      std::string title;
      bool operator==(const binding &) const = default;
    };

    // Studio saves the chosen provider game ID on the UUID. Catalog choices save it in the
    // checked credit bound to the player's image. Two different picks need player review.
    std::optional<binding> previous_pick(const media_view &view) {
      const auto &manifest = view.manifest;
      std::optional<binding> result;
      const auto accept = [&](const json &value, const char *title) {
        const auto text = value.value("provider_game_id","");
        uint64_t id = 0;
        const auto [end,error] = std::from_chars(text.data(),text.data()+text.size(),id);
        if (error != std::errc{} || end != text.data()+text.size() || !id) return true;
        if (result && result->id != id) return false;
        result = binding{id,value.value(title,"")};
        return true;
      };
      const auto meta = manifest.find("match");
      if (meta != manifest.end() && meta->is_object() && meta->value("provider","") == "steamgriddb" &&
          std::any_of(view.cached.begin(),view.cached.end(),[](const auto &a){ return a.source == game_artwork::source_e::override; }))
        accept(*meta,"title");
      for (const auto &asset : manifest.at("assets"))
        if (asset.value("selection","") == "provider" && asset.value("provider_id","") == "steamgriddb" && !accept(asset,"match"))
          return binding{0,{}};
      return result;
    }

    struct job {
      std::shared_ptr<registry> catalog;
      std::shared_ptr<const state> policy;
      std::shared_ptr<const proc::library_artwork_index_t> library;
      std::string uuid, provider;
      uint64_t credentials;
      std::optional<binding> match;
      const proc::library_artwork_entry_t &game() const { return library->at(uuid); }
      const package &plugin() const { return policy->packages.at(provider); }
      std::string title() const { return game().rom_edition.empty() ? game().name : game().rom_edition; }
    };

    // The caller holds the inventory lock and then the ordinary artwork lock through publication.
    // Check the same known profile, catalog generation, published games and live key at every I/O boundary.
    struct authority {
      const std::atomic_bool &stopping;
      std::mutex &inventory;
      const std::function<bool()> &configured;

      void check(const job &j) const {
        if (stopping || host() != j.catalog || j.catalog->snapshot() != j.policy ||
            proc::proc.library_artwork_index() != j.library ||
            (j.provider == "steamgriddb" && (j.credentials != credentials_generation() || !configured()))) throw changed{};
      }
      media_view media(const job &j) const {
        const auto &g = j.game();
        const auto appdata = platf::appdata();
        const auto configured_poster = configured_artwork_image(g.image_path,g.utility);
        const auto posters = local_artwork_candidates(j.uuid,g.steam_appid,configured_poster,appdata);
        return read_media(appdata,*j.policy,j.uuid,g.name,g.utility,posters,{},g.launcher);
      }
      std::optional<binding> binding_for(const job &j) const {
        std::lock_guard lock(inventory);
        check(j);
        auto art_lock = game_artwork::acquire_artwork_override_read_lock();
        return previous_pick(media(j));
      }
      std::set<std::string> missing(const job &j) const {
        const auto view = media(j);
        if (j.provider == "steamgriddb" && previous_pick(view) != j.match) throw changed{};
        const auto configured_poster = configured_artwork_image(j.game().image_path,j.game().utility);
        std::set<std::string> result;
        if (view.lookup) for (const auto &role : j.plugin().info.at("roles")) {
          const auto name = role.get<std::string>();
          if (!view.manifest.at("assets").contains(name) && (name != "poster" || configured_poster.empty()))
            result.insert(name);
        }
        return result;
      }
      std::set<std::string> remaining(const job &j) const {
        std::lock_guard lock(inventory);
        check(j);
        auto art_lock = game_artwork::acquire_artwork_override_read_lock();
        return missing(j);
      }
      void save(const job &j, kind role, media_image image) const {
        std::lock_guard lock(inventory);
        check(j);
        auto art_lock = game_artwork::acquire_artwork_cache_write_lock();
        if (!missing(j).contains(std::string(game_artwork::kind_name(role)))) return;
        image.credit["selection"] = "automatic";
        write_media_role(platf::appdata(),j.uuid,role,std::move(image),true);
      }
    };

    void steamgriddb(const job &j, const authority &access, const transport_factory &factory) {
      const auto transport = factory();
      const providers::transport_t read = [&](const providers::request_t &req, std::uintmax_t bound) {
        const auto open = access.remaining(j);
        if (open.empty() || (req.kind && !open.contains(std::string(game_artwork::kind_name(*req.kind))))) throw changed{};
        auto result = transport(req,bound);
        if (!result) throw unavailable{1min};
        if (result->status_code == 429 || result->status_code >= 500)
          throw unavailable{std::chrono::seconds(result->retry_after_seconds)};
        if (result->status_code == 401 || result->status_code == 403) throw std::runtime_error("Artwork access refused");
        require(result->body.size() <= bound && (result->final_url.empty() || result->final_url == req.url), "Invalid artwork response");
        return result;
      };
      std::optional<uint64_t> match;
      if (j.match) {
        match = j.match->id;
      } else {
        const bool steam = game_artwork::is_valid_steam_appid(j.game().steam_appid);
        const auto lookup = steam ? providers::plan_steamgriddb_steam_game(j.game().steam_appid) : providers::plan_steamgriddb_search(j.title());
        if (!lookup || (!steam && providers::automatic_title_key(j.title()).empty())) return;
        const auto response = read(*lookup,game_artwork::manual::maximum_listing_bytes);
        if (response->status_code != 200) return;
        const std::string answer(response->body.begin(),response->body.end());
        match = steam ? providers::parse_steamgriddb_steam_game_id(answer) : providers::select_steamgriddb_title_match(j.title(),answer);
      }
      if (!match) return;
      for (const auto &list : providers::plan_steamgriddb_assets(*match)) {
        if (!access.remaining(j).contains(std::string(game_artwork::kind_name(*list.kind)))) continue;
        const auto listing = read(list,game_artwork::manual::maximum_listing_bytes);
        if (listing->status_code != 200) continue;
        const std::string body(listing->body.begin(),listing->body.end());
        const auto choices = providers::parse_steamgriddb_choices(*list.kind,body,3,true);
        for (const auto &image : choices) {
          if (!online::image_origin(image.asset_url)) continue;
          online::selection selected;
          selected.match_id = std::to_string(*match);
          selected.title = j.match ? j.match->title : j.title();
          selected.artist = image.artist;
          selected.asset_id = image.asset_id;
          game_artwork::manual::preview_t pick {{},j.uuid,*list.kind,{},{},0,game_artwork::manual::choice_source_t{selected.match_id,image.asset_url}};
          std::exception_ptr interrupted;
          auto fetched = game_artwork::manual::cover_image_for_pick(pick,[&](const auto &request,auto bound) {
            try { return read(request,bound); }
            catch (...) { interrupted = std::current_exception(); throw; }
          });
          if (interrupted) std::rethrow_exception(interrupted);
          if (!fetched.image) continue;
          const auto &info = j.plugin().info;
          std::optional<media_image> result;
          try { result = online::credited_image(*fetched.image,selected,j.provider,info.at("digest"),info.at("name"),info.at("version")); }
          catch (const std::invalid_argument &) { continue; }
          access.save(j,*list.kind,std::move(*result));
          break;
        }
      }
    }

    void box_art(const job &j, const authority &access, libretro::review_databases &databases) {
      const auto &g = j.game();
      const auto *system = libretro::find_system(g.rom_system);
      if (!system || !system->box_art || !contract::display_text(g.rom_edition,240)) return;
      const libretro::fetch fetch = [&](const std::string &url, size_t bound) {
        if (!access.remaining(j).contains("poster")) throw changed{};
        return libretro::https_get(url,bound,8000);
      };
      const auto &info = j.plugin().info;
      const auto cache_key = j.policy->profile.string() + "/" + info.at("digest").get<std::string>() + "/" + std::to_string(j.policy->revision);
      const auto db = databases.get(cache_key,*system,fetch);
      const auto record = libretro::lookup(*db,*system,g.rom_edition);
      if (!record.has_box_path) return;
      const art_import::scope scope {{},j.provider,info.at("name"),info.at("version"),info.at("digest"),json::array(),{}};
      auto selected = libretro::choose(fetch,scope,record,{{"image_index",0}});
      access.save(j,kind::poster,{std::move(selected.bytes),std::move(selected.mime),std::move(selected.credit)});
    }
  }

  json status(const state &catalog, bool key_configured) {
    auto rows = json::array();
    bool connected = false;
    for (const auto &id : catalog.order) {
      const auto &p = catalog.packages.at(id);
      if (p.info.at("kind") != "artwork") continue;
      const bool automatic = capable(p);
      const bool available = ready(p,key_configured);
      rows.push_back({{"id",id},{"mode",automatic ? "automatic" : "review"},{"ready",available}});
      connected |= automatic && available;
    }
    auto &e = events();
    std::lock_guard lock(e.mutex);
    const auto count = catalog.artwork_autofill && connected ? e.pending : 0U;
    return {{"enabled",catalog.artwork_autofill},{"state",!catalog.artwork_autofill ? "off" : !connected ? "waiting" : count ? "working" : "idle"},
            {"pending",count},{"providers",std::move(rows)}};
  }

  void run(const std::atomic_bool &stopping, std::mutex &library_mutex,
           const std::function<bool()> &key_configured, const transport_factory &transport) {
    const authority access {stopping,library_mutex,key_configured};
    retry_windows retries;
    libretro::review_databases databases;
    auto &event = events();
    while (!stopping) {
      uint64_t generation;
      { std::lock_guard lock(event.mutex); generation = event.generation; }
      try {
        const auto catalog = host();
        const auto policy = catalog->snapshot();
        const auto library = proc::proc.library_artwork_index();
        std::vector<std::string> adapters;
        for (const auto &id : policy->order) {
          const auto &p = policy->packages.at(id);
          if (capable(p) && ready(p,id != "steamgriddb" || key_configured())) adapters.push_back(id);
        }
        if (policy->error.empty() && policy->artwork_autofill && !adapters.empty() && library) {
          retries.open(config::stream.file_apps);
          retries.expire();
          std::map<std::string,unsigned> titles;
          std::vector<std::string> games;
          for (const auto &[uuid,g] : *library) {
            if ((!g.game && g.launcher.empty()) || !policy->visible_uuid(uuid) || !game_artwork::is_valid_uuid(uuid)) continue;
            games.push_back(uuid);
            if (g.game) ++titles[providers::automatic_title_key(g.rom_edition.empty() ? g.name : g.rom_edition)];
          }
          std::sort(games.begin(),games.end());
          unsigned left = games.size();
          for (const auto &uuid : games) {
            pending(left--);
            for (const auto &id : adapters) {
              if (retries.blocked(id)) continue;
              job j{catalog,policy,library,uuid,id,credentials_generation(),{}};
              access.check(j);
              if (id == "libretro-artwork" && j.game().rom_edition.empty()) continue;
              if (id == "steamgriddb") {
                try { j.match = access.binding_for(j); }
                catch (const std::exception &) { continue; }  // An unreadable game must not stop the remaining library.
                if (j.match && !j.match->id) continue;
                if (!j.match && (!j.game().launcher.empty() ||
                    (!game_artwork::is_valid_steam_appid(j.game().steam_appid) &&
                     titles[providers::automatic_title_key(j.title())] != 1))) continue;
              }
              const auto key = digest(json::array({uuid,j.game().identity,id,j.plugin().info.at("digest"),j.match ? j.match->id : 0}).dump());
              if (retries.skip(key,id,uuid)) continue;
              try {
                if (access.remaining(j).empty()) continue;
                if (id == "steamgriddb") steamgriddb(j,access,transport);
                else box_art(j,access,databases);
                if (!access.remaining(j).empty()) retries.miss(key,id,uuid);
              } catch (const std::invalid_argument &) {
                retries.miss(key,id,uuid);
              } catch (const libretro::temporary_failure &failure) {
                retries.unavailable(id,std::chrono::seconds(failure.retry_after));
              } catch (const unavailable &failure) {
                retries.unavailable(id,failure.delay);
              } catch (const std::exception &) {
                retries.unavailable(id,1min);
              }
              std::unique_lock lock(event.mutex);
              event.changed.wait_for(lock,150ms,[&]{return stopping || event.generation != generation;});
              if (stopping || event.generation != generation) throw changed{};
            }
          }
        }
      } catch (const changed &) {
        pending(0);
        continue;
      } catch (const std::exception &) {
        // An unavailable or interrupted library may be retried after the next host change or timer.
      }
      retries.flush();
      pending(0);
      std::unique_lock lock(event.mutex);
      event.changed.wait_for(lock,retries.wait(),[&]{return stopping || event.generation != generation;});
    }
  }
}
