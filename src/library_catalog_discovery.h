// Source packages select records and filters. Only the host maps a capability
// to files and turns a validated identity into a saved launch route.
#pragma once

#include "game_artwork.h"
#include "library_catalog_sources.h"
#include "library_catalog_heroic.h"
#include "library_catalog_eden.h"
#include "library_catalog_lutris.h"
#include "library_catalog_steam_accounts.h"

#include <charconv>
#include <functional>

namespace library_catalog {
  // Only plain/quoted scalar values on unindented lines are data. YAML tags,
  // aliases, block scalars, nested game settings and commands are never evaluated.
  inline json yaml_fields(std::string_view text) {
    json result = json::object();
    while (!text.empty()) {
      const auto end = text.find('\n');
      auto line = text.substr(0, end);
      text = end == text.npos ? std::string_view{} : text.substr(end + 1);
      if (line.empty() || std::isspace(static_cast<unsigned char>(line.front())) || line.front() == '#') continue;
      const auto sep = line.find(':');
      if (!sep || sep == line.npos || sep > 48) continue;
      const std::string key(line.substr(0, sep));
      if (!std::all_of(key.begin(),key.end(),[](unsigned char c){ return std::isalnum(c) || c == '_'; })) continue;
      auto value = line.substr(sep+1);
      const auto first = value.find_first_not_of(" \t");
      if (first == value.npos) continue;
      value.remove_prefix(first);
      const auto last = value.find_last_not_of(" \t\r");
      if (last == value.npos) continue;
      value = value.substr(0,last+1);
      if (value.front() == '"' || value.front() == '\'') {
        if (value.size() < 2 || value.back() != value.front()) continue;
        value = value.substr(1,value.size()-2);
      } else if (value.find_first_of("!&*|>{}[]#") != value.npos) continue;
      require(!result.contains(key) && result.size() < 256, "Duplicate or oversized record");
      if (value.size() <= 512) result[key] = std::string(value);
    }
    return result;
  }

  inline std::string record_key(const json &game) {
    const auto source = field_text(game,"source");
    if (source == "steam") return "steam:" + field_text(game,"appid");
    if (source == "eden" || (source == "lutris" && game.contains("game_id")))
      return source + ":" + field_text(game,"install") + ":" + field_text(game,"identity");
    if (source == "lutris") return "lutris:" + field_text(game,"slug");
    return "heroic:" + field_text(game,"store") + ":" + field_text(game,"app_name");
  }

  inline std::string lutris_numeric_command(const json &game) {
    const auto number = field_text(game,"game_id"), install = field_text(game,"install");
    require((install == "native" || install == "flatpak") && !number.empty() && number.size() <= 19 && number[0] != '0' &&
            std::all_of(number.begin(),number.end(),contract::digit),"Invalid Lutris launch identity");
    return std::string(install == "flatpak" ? "setsid flatpak run net.lutris.Lutris " : "setsid lutris ") + "lutris:rungameid/" + number;
  }

  inline bool saved_launcher_record(const json &saved, const json &game) {
    const auto owner = field_text(game,"source_id");
    if (!owner.empty() && field_text(saved,"catalog-source-id") == owner &&
        field_text(saved,"catalog-record-id") == record_key(game)) return true;
    if (source_named(field_text(saved,"source"),"manual")) return false;
    const auto source = field_text(game,"source");
    if (source == "eden") return false;
    if (source == "lutris" && game.contains("game_id")) {
      const auto install = field_text(game,"install");
      if (saved.contains("lutris-game-id"))
        return field_text(saved,"lutris-install") == install && field_text(saved,"lutris-game-id") == field_text(game,"game_id");
      // A pre-database import can be linked only to its exact installation and
      // original slug route. Duplicate slugs are handled as ambiguous in Review.
      const auto slug = field_text(game,"slug");
      const auto cmd = game_library::lutris_launch_command(slug,*game_library::heroic_install_from_name(install));
      return field_text(saved,"cmd") == cmd || saved.value("detached",json::array()) == json::array({cmd});
    }
    if (source == "heroic") {
      const auto parsed = game_library::heroic_game_from_metadata(field_text(game,"app_name"),field_text(game,"store"),
        field_text(game,"runner"),field_text(game,"install"));
      return parsed && same_heroic_game(saved,*parsed);
    }
    const bool steam = source == "steam";
    const auto id = field_text(game,steam ? "appid" : "slug");
    if (field_text(saved,steam ? "steam-appid" : "lutris-slug") == id) return true;
    const auto cmd = steam ? "setsid steam steam://rungameid/" + id :
      game_library::lutris_launch_command(id, *game_library::heroic_install_from_name(field_text(game,"install")));
    if (field_text(saved,"cmd") == cmd) return true;
    const auto cmds = saved.find("detached");
    return cmds != saved.end() && cmds->is_array() && std::find(cmds->begin(),cmds->end(),cmd) != cmds->end();
  }

  // The actual installation used for a reviewed record. Never deserialize an artwork root from a request.
  using reviewed_art_homes = std::map<std::string, fs::path>;

  template<class Homes>
  json discover_sources(const state &policy, const json &existing, Homes homes, const source_observer &observe = {},
                        const std::set<std::string> &wanted = {}, std::map<std::string,json> *eden_files = nullptr,
                        reviewed_art_homes *art_homes = nullptr) {
    json out {{"status",true},{"source_inputs",json::object()}};
    for (auto field : {"steam_games","heroic_games","lutris_games","eden_games","epic_games","epic_warnings","emulator_games","library_sources","warnings"})
      out[field] = json::array();
    std::optional<std::vector<fs::path>> roots;
    std::set<std::string> seen;
    for (const auto &[id,p] : policy.packages) {
      if (!policy.error.empty() || p.store.empty() || !p.active() || p.info.at("api") == 9) continue;
      if (!wanted.empty() && !wanted.contains(p.store) &&
          std::none_of(wanted.begin(), wanted.end(), [&](const auto &store) { return p.supplies(store); })) continue;
      if (!roots) roots = homes();
      std::string status = "missing";
      size_t file_count = 0, bytes_left = 16 * 1024 * 1024;
      const auto observe_input = [&](const fs::path &path) { if (observe) observe(path); };
      auto read = [&](const fs::path &path, size_t max) {
        require(++file_count <= 4096 && bytes_left > 0,"Source read budget exhausted");
        observe_input(path);
        auto bytes = read_catalog_file(path,(std::min)(bytes_left,max));
        bytes_left -= bytes.size();
        if (p.info.at("api") != 5 && p.info.at("api") != 6) status = "available";
        return bytes;
      };
      const auto record_error = [&](const std::exception &e) {
        const auto *os = dynamic_cast<const std::system_error *>(&e);
        if (os && (os->code() == std::errc::no_such_file_or_directory || os->code() == std::errc::not_a_directory)) return;
        if (status != "available") status = os && os->code() == std::errc::permission_denied ? "denied" : "unavailable";
        if (out["warnings"].size() < 8) out["warnings"].push_back(id + ": " + e.what());
      };
      const auto &r = p.recipe;
      unsigned eden_entries_left = 8192;
      steam_folder_inventory extra;
      if (p.info.contains("library_folders") && !p.steam_folders.empty()) {
        extra = checked_steam_folders(policy,p,*roots,false,observe);
        if (!extra.stale.empty()) policy.retire_steam_folders(policy.revision,extra.stale);
      }
      for (const auto &install : p.installations) {
        // Prefer native when both installations have the same canonical game.
        // Duplicate records are resolved below in favor of the native route.
        for (const auto &home : *roots) {
          if (!home.is_absolute() || roots->size() > 8) continue;
          if (p.info.contains("steam_account_artwork") && home != roots->front()) continue;
          auto add = [&](json row) {
            const auto key = record_key(row);
            auto &games = out[field_text(row,"source") + "_games"];
            if (!seen.insert(key).second) {
              const auto preferred = p.steam_account ? p.steam_account->installation : "native";
              if (install != preferred) return;
              auto old = std::find_if(games.begin(),games.end(),[&](const auto &entry){ return record_key(entry) == key; });
              if (old == games.end() || field_text(*old,"install") == preferred) return;
              games.erase(old);
            }
            require(games.size() < 4096, "Source result exceeds limit");
            if (art_homes && p.info.contains("native_artwork") && (id == "steam" || row.value("unique_slug",false)))
              art_homes->insert_or_assign(key,home);
            row["source_id"] = id;
            row["already_imported"] = std::any_of(existing.begin(),existing.end(),[&](const auto &app){ return saved_launcher_record(app,row); });
            row["batch_review"] = digest(json::array({p.info.at("digest"),policy.revision,row}).dump());
            games.push_back(std::move(row));
          };
#ifdef __linux__
          if (p.info.at("api") == 6 || p.lutris_database()) {
            if (home != roots->front()) continue;
            if (!installed_source_program(home,install,id)) continue;
            try {
              if (id == "eden") {
                const auto root = install == "native" ? source_xdg_root(home,"XDG_CONFIG_HOME",".config")/"eden" : home/".var/app/dev.eden_emu.eden/config/eden";
                const auto ini = read(root/"qt-config.ini",512*1024);
                discover_eden_files(ini,home,install,observe_input,[&](json game,const json &binding) {
                  if (eden_files) (*eden_files)[record_key(game)] = binding;
                  add(std::move(game));
                },status,eden_entries_left,out["warnings"]);
              } else {
                const auto root = install == "native" ? source_xdg_root(home,"XDG_DATA_HOME",".local/share")/"lutris" : home/".var/app/net.lutris.Lutris/data/lutris";
                const auto config = install == "native" ? source_xdg_root(home,"XDG_CONFIG_HOME",".config")/"lutris" : home/".var/app/net.lutris.Lutris/config/lutris";
                lutris_db::require_default_database(config,root,observe_input);
                observe_input(root/"pga.db");
                auto games = lutris_db::installed(root/"pga.db",install);
                std::map<std::string,unsigned> slugs;
                for (const auto &game : games) ++slugs[field_text(game,"slug")];
                for (auto &game : games) {
                  game["unique_slug"] = slugs[field_text(game,"slug")] == 1;
                  add(std::move(game));
                }
                status = "available";
              }
            } catch (const std::exception &e) { record_error(e); }
            continue;
          }
#endif
          if (p.info.at("api") == 5) {
            const auto root = install == "native" ? home/".config/heroic" : home/".var/app/com.heroicgameslauncher.hgl/config/heroic";
            for (const auto &input : heroic_inputs) {
              if (!wanted.empty() && !wanted.contains(p.store) && !wanted.contains(input.store)) continue;
              discover_heroic_store(input, install, status, [&](const char *path) { return read(root/path, 2*1024*1024); },
                                    [&](const auto &game) { add(heroic_row(game, false)); }, record_error);
            }
            continue;
          }
          if (r.at("format") == "json-object-values") {
            const auto root = install == "native" ? home/".config/heroic" : home/".var/app/com.heroicgameslauncher.hgl/config/heroic";
            try {
              const auto doc = parse(read(root/"legendaryConfig/legendary/installed.json", 2*1024*1024));
              require(doc.is_object() && doc.size() <= 4096,"Oversized or invalid installed library");
              for (const auto &[key,v] : doc.items()) {
                if (!v.is_object() || !v.contains(r.at("require_key").get<std::string>()) ||
                    v.at(r.at("require_key").get<std::string>()) != r.at("require_value")) continue;
                const auto game_id = field_text(v,r.at("id_key").get_ref<const std::string &>().c_str());
                if (key != game_id) continue;
                auto game = game_library::heroic_game_from_metadata(game_id,p.store,game_library::heroic_runner_for_store(p.store),install);
                if (!game) continue;
                game->name = label(v.at(r.at("name_key").get<std::string>()),256);
                const auto native = v.find("is_linux_native");
                game->platform = game_library::normalize_heroic_platform(field_text(v,"platform"), native != v.end() && *native == true);
                add(heroic_row(*game,false));
              }
            } catch (const std::exception &e) { record_error(e); }
            continue;
          }
          const bool steam = r.at("format") == "valve-kv1";
          std::vector<fs::path> dirs;
          if (steam) {
            dirs = {steam_installation_path(home,install)/"steamapps"};
            if (install == "native") dirs.push_back(home/".steam/steam/steamapps");
          }
          else if (install == "native") dirs = {home/".config/lutris/games",home/".local/share/lutris/games"};
          else dirs = {home/".var/app/net.lutris.Lutris/config/lutris/games",home/".var/app/net.lutris.Lutris/data/lutris/games"};
          auto scan_directory = [&](const fs::path &dir,int approved_fd) {
            try {
              observe_input(dir);
              auto names =
#ifdef __linux__
                approved_fd >= 0 ? catalog_directory_names_at(approved_fd,4096) :
#endif
                catalog_directory_names(dir,4096);
              for (const auto &name : names) {
                if (file_count >= 4096 || !bytes_left) break;
                const bool acf = name.starts_with("appmanifest_") && name.ends_with(".acf") && name.size() > 16 &&
                    game_artwork::is_valid_steam_appid(name.substr(12,name.size()-16));
                if (steam ? !acf : !(name.ends_with(".yml") || name.ends_with(".yaml"))) continue;
                try {
                  std::string bytes;
#ifdef __linux__
                  if (approved_fd >= 0) {
                    ++file_count;
                    observe_input(dir/name);
                    catalog_fd file {::openat(approved_fd,name.c_str(),O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)};
                    if (file.fd < 0) throw std::system_error(errno,std::generic_category(),"Steam manifest");
                    bytes = read_catalog_descriptor(file.fd,(std::min)(bytes_left,size_t{65536}));
                    bytes_left -= bytes.size();
                    status = "available";
                  } else
#endif
                    bytes = read(dir/name,65536);
                  const auto v = steam ? kv1_fields(bytes) : yaml_fields(bytes);
                  const auto title = label(v.at(r.at("name_key").get<std::string>()),256);
                  std::string game_id = field_text(v,r.at("id_key").get_ref<const std::string &>().c_str());
                  if (steam) {
                    uint32_t number = 0;
                    const auto parsed = std::from_chars(game_id.data(),game_id.data()+game_id.size(),number);
                    if (!game_artwork::is_valid_steam_appid(game_id) || parsed.ec != std::errc{} ||
                        name != "appmanifest_" + game_id + ".acf" || number < r.at("min_id").get<uint32_t>() ||
                        field_text(v,r.at("require_key").get_ref<const std::string &>().c_str()) != r.at("require_value").get<std::string>() ||
                        std::any_of(r.at("exclude_names_containing").begin(),r.at("exclude_names_containing").end(),
                          [&](const auto &filter){ return title.find(filter.template get<std::string>()) != std::string::npos; })) continue;
                  } else {
                    if (game_id.empty()) game_id = field_text(v,r.at("fallback_id_key").get_ref<const std::string &>().c_str());
                    if (!game_library::is_lutris_slug_safe(game_id)) continue;
                  }
                  add(json{{"source",p.store},{"install",install},{"name",title},{steam ? "appid" : "slug",game_id}});
                } catch (const std::exception &e) { record_error(e); }
              }
            } catch (const std::exception &e) { record_error(e); }
          };
          for (const auto &dir : dirs) scan_directory(dir,-1);
#ifdef __linux__
          if (steam && install == "native") for (const auto &[folder_id,folder] : extra.rows) {
            if (folder.manifests && !extra.stale.contains(folder_id))
              scan_directory(folder.path/"steamapps",folder.manifests->fd);
          }
          if (install == "native") extra.rows.clear();
#endif
        }
      }
      out["source_inputs"][id] = status;
    }
    return out;
  }

  template<class SteamRoute>
  json launcher_app(const json &game, SteamRoute steam_route) {
    const auto source = field_text(game,"source");
    json app {{"name",game.at("name")},{"source",source},{"uuid",""},{"cmd",""},{"auto-detach",true},{"wait-all",true},
              {"exit-timeout",5},{"game-category","game"}};
    if (source == "steam") {
      const auto id = field_text(game,"appid");
      app["steam-appid"] = id;
      if (game.at("install") == "flatpak") {
        app["catalog-launch"] = {{"action","steam"},{"target",record_key(game)},{"installation","flatpak"}};
        app["detached"] = json::array({"setsid flatpak run com.valvesoftware.Steam steam://rungameid/" + id});
        app["prep-cmd"] = json::array({{{"undo","setsid -f flatpak run com.valvesoftware.Steam -shutdown"}}});
        app["steam-launch-mode"] = "direct";
      } else steam_route(app,id);
    } else if (source == "heroic") {
      for (const auto &[from,to] : {std::pair{"app_name","heroic-app-name"},{"store","heroic-store"},{"install","heroic-install"},{"runner","heroic-runner"}})
        app[to] = game.at(from);
      if (game.contains("platform")) app["heroic-platform"] = game.at("platform");
      app["detached"] = json::array({game.at("cmd")});
      app["exclude-global-prep-cmd"] = true;
    } else {
      app["lutris-slug"] = game.at("slug");
      app["lutris-install"] = game.at("install");
      if (game.contains("game_id")) {
        const auto number = field_text(game,"game_id");
        app["lutris-game-id"] = number;
        app["catalog-launch"] = {{"action","lutris-game-id"},{"target",number},{"installation",game.at("install")}};
        app["detached"] = json::array({lutris_numeric_command(game)});
      } else {
        app["detached"] = json::array({game_library::lutris_launch_command(field_text(game,"slug"),*game_library::heroic_install_from_name(field_text(game,"install")))});
      }
    }
    return app;
  }

  template<class Homes, class SteamRoute>
  json prepare_import(const state &policy, const json &selected, const json &existing, Homes homes, SteamRoute steam_route,
                      const source_observer &observe = {}, reviewed_art_homes *art_homes = nullptr) {
    require(selected.is_array() && selected.size() <= 256,"Choose up to 256 games");
    json additions = json::array();
    if (selected.empty()) return additions;
    std::set<std::string> wanted, imported;
    for (const auto &row : selected) {
      const auto source = field_text(row,"source");
      require(source == "heroic" || source == "steam" || source == "lutris","No installed package supports this source");
      const auto store = source == "heroic" ? field_text(row,"store") : source;
      const auto install = source == "steam" ? "native" : field_text(row,"install");
      require(!install.empty() && policy.allows(store,install),"Review the source and grant access before importing");
      wanted.insert(store);
    }
    const auto scan = discover_sources(policy,existing,homes,observe,wanted,nullptr,art_homes);
    for (const auto &row : selected) {
      const auto source = field_text(row,"source"), key = record_key(row);
      const auto &games = scan.at(source+"_games");
      auto it = std::find_if(games.begin(),games.end(),[&](const auto &g) {
        if (source == "lutris" && g.contains("game_id") && !row.contains("identity"))
          return field_text(row,"slug") == field_text(g,"slug") && field_text(row,"install") == field_text(g,"install") &&
                 field_text(row,"batch_review") == field_text(g,"batch_review");
        return record_key(g) == key && (source == "steam" || field_text(row,"install") == field_text(g,"install"));
      });
      require(it != games.end(),"The selected installation changed. Scan again.");
      if (it->at("already_imported") == true || !imported.insert(record_key(*it)).second) continue;
      require(field_text(row,"batch_review") == field_text(*it,"batch_review"),
              "The reviewed game or its permission changed. Scan again.");
      auto app = launcher_app(*it,steam_route);
      app["catalog-source-id"] = it->at("source_id");
      app["catalog-record-id"] = record_key(*it);
      additions.push_back(std::move(app));
    }
    return additions;
  }
}  // namespace library_catalog
