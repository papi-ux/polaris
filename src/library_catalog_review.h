// Player review, confirmation and publication operate on the active saved library.
// The only filesystem inputs below are fixed by the host for the current profile.
#pragma once

#include "library_catalog_discovery.h"
#include "library_catalog_local_games.h"

namespace library_catalog {
  inline json portable_proposals(const state &s, const std::string &id, const package &p, const source_observer &observe) {
    const auto read = [&](const fs::path &file) {
      if (observe) observe(file);
      return parse(read_catalog_file(file,65536));
    };
    const auto policy = read(s.profile / "catalog-approved-targets.json");
    require(policy.is_object() && policy.size() <= 64, "Invalid desktop approval policy");
    std::set<std::string> allowed;
    for (const auto &[owner,targets] : policy.items()) {
      require(valid_id(owner) && targets.is_array() && targets.size() <= 256, "Invalid desktop approval policy");
      std::set<std::string> unique;
      for (const auto &target : targets) {
        const auto value = label(target,128);
        require(contract::desktop_id(value) && unique.insert(value).second, "Invalid desktop approval");
      }
      if (owner == id) allowed = std::move(unique);
    }
    const auto records = read(s.profile / "catalog-inputs" / id / "records.json");
    require(records.is_object() && records.size() <= 256, "Invalid source record inventory");
    json proposed = json::array();
    for (const auto &[key,fields] : records.items()) {
      require(contract::record_id(key) && fields.is_object() && fields.size() <= 16, "Invalid source record");
      for (const auto &[name,v] : fields.items()) {
        require(contract::identifier(name), "Invalid source field name");
        const bool integer = v.is_number_unsigned() ? v.get<uint64_t>() <= INT32_MAX :
          v.is_number_integer() && v.get<int64_t>() >= INT32_MIN && v.get<int64_t>() <= INT32_MAX;
        require(v.is_null() || v.is_boolean() || integer || (v.is_string() && v.get_ref<const std::string &>().size() <= 256),
                "Source fields must be bounded scalar values");
      }
      const auto &r = p.recipe;
      require(fields.at(r.at("id_key").get<std::string>()) == key, "Source record identity changed");
      const auto title = label(fields.at(r.at("title_key").get<std::string>()));
      const auto target = label(fields.at(r.at("target_key").get<std::string>()),128);
      require(contract::display_text(title,120) && contract::desktop_id(target), "Invalid source title or desktop ID");
      if (allowed.contains(target)) proposed.push_back({{"source_id",id},{"record_id",key},{"title",title},
        {"launch",{{"action","desktop-id"},{"target",target}}}});
    }
    return proposed;
  }

  inline std::string desktop_command(const json &launch) {
    const auto target = field_text(launch,"target");
    require(launch.at("action") == "desktop-id" && contract::desktop_id(target), "Invalid desktop launch target");
    return "gtk-launch " + target;
  }

  inline bool owns_record(const json &saved, const std::string &source, const std::string &record) {
    return field_text(saved,"catalog-source-id") == source && field_text(saved,"catalog-record-id") == record;
  }

  inline std::string reviewed_heroic_platform(const json &proposal, const json *saved) {
    const auto game = proposal.find("legacy");
    if (game == proposal.end() || field_text(*game,"source") != "heroic") return {};
    // Linking also accepts historical commands and other installations of the
    // same game. Their platform cannot be established by this installed record.
    if (saved && (saved->contains("heroic-platform") || !heroic_source(field_text(*saved,"source")) ||
        field_text(*saved,"heroic-app-name") != field_text(*game,"app_name") ||
        field_text(*saved,"heroic-store") != field_text(*game,"store") ||
        field_text(*saved,"heroic-runner") != field_text(*game,"runner") ||
        field_text(*saved,"heroic-install") != field_text(*game,"install"))) return {};
    return field_text(*game,"platform");
  }

  // Only the review operation may establish plugin ownership. Ordinary app
  // editors, including older clients, can still edit their saved launcher.
  inline void preserve_source_identity(json &input,const json &saved) {
    const auto uuid = field_text(input,"uuid");
    for (const auto *field : {"catalog-source-id","catalog-record-id","catalog-launch","catalog-eden-file","catalog-local-game","catalog-rom","lutris-game-id","heroic-platform"}) input.erase(field);
    if (uuid.empty()) return;
    for (const auto &row : saved) {
      if (field_text(row,"uuid") != uuid) continue;
      for (const auto *field : {"catalog-source-id","catalog-record-id","catalog-launch","catalog-eden-file","catalog-local-game","catalog-rom","lutris-game-id"})
        if (row.contains(field)) input[field] = row.at(field);
      // A reviewed platform belongs to this installation of this game.
      if (row.contains("heroic-platform") && heroic_source(field_text(input,"source")) && heroic_source(field_text(row,"source")) &&
          field_text(input,"heroic-app-name") == field_text(row,"heroic-app-name") &&
          field_text(input,"heroic-store") == field_text(row,"heroic-store") &&
          field_text(input,"heroic-runner") == field_text(row,"heroic-runner") &&
          field_text(input,"heroic-install") == field_text(row,"heroic-install"))
        input["heroic-platform"] = row.at("heroic-platform");
      return;
    }
  }

  // A token binds every field shown, the bytes that supplied it and the saved
  // match including its route. Changing either input invalidates confirmation.
  template<class Homes>
  json review_source(const state &s, const std::string &id, const json &saved, Homes homes, const source_observer &observe = {}, std::map<std::string,json> *eden_files = nullptr,
                     reviewed_art_homes *art_homes = nullptr) {
    const auto it = s.packages.find(id);
    require(it != s.packages.end() && it->second.info.at("kind") == "source" && it->second.active(),
            "Connect this game source before discovery");
    const auto &p = it->second;
    json candidates = json::array();
    std::string input = "available";
    const bool portable = p.info.at("api") == 2;
    std::map<std::string,json> current_files;
    if (!eden_files) eden_files = &current_files;
    json warnings = json::array();
    const bool local = p.info.at("api") == 9;
#ifdef __linux__
    if (local) {
      const auto roots=homes();
      require(!roots.empty() && roots.front().is_absolute(),"The player’s home is unavailable.");
      candidates=local_games::proposals(p,roots.front(),saved,warnings,input,*eden_files);
    } else
#endif
    if (portable) {
      candidates = portable_proposals(s,id,p,observe);
    } else {
      const auto scan = discover_sources(s,saved,homes,observe,{p.store},eden_files,art_homes);
      input = scan.at("source_inputs").at(id);
      warnings = scan.at("warnings");
      for (const auto *field : {"steam_games","heroic_games","lutris_games","eden_games"}) {
        for (const auto &g : scan.at(field)) {
          const auto record = record_key(g);
          json launch {{"action",field_text(g,"source")},{"target",record},{"installation",g.at("install")}};
          if (p.info.at("api") == 6 || p.lutris_database()) {
            const bool eden = p.store == "eden";
            launch["action"] = eden ? "eden-file" : "lutris-game-id";
            launch["target"] = g.at(eden ? "identity" : "game_id");
          }
          candidates.push_back({{"source_id",id},{"record_id",record},{"title",g.at("name")},{"launch",launch},{"legacy",g}});
        }
      }
    }
    for (auto &row : candidates) {
      const auto record = field_text(row,"record_id");
      const json *match = nullptr;
      unsigned count = 0;
      for (const auto &app : saved) {
        const bool exact = owns_record(app,id,record);
        const auto source = field_text(app,"source");
        if (!exact && (portable || local || source_named(source,"manual") || !saved_launcher_record(app,row.at("legacy")))) continue;
        ++count;
        match = &app;
      }
      std::string decision = "import";
      if (match) {
        const auto uuid = field_text(*match,"uuid");
        const bool owned = owns_record(*match,id,record);
        bool changed_route = portable && (match->value("catalog-launch",json(nullptr)) != row.at("launch") ||
          !field_text(*match,"cmd").empty() || match->value("detached",json::array()) !=
              json::array({desktop_command(row.at("launch"))}));
        const auto legacy = row.find("legacy");
        const bool db_record = legacy != row.end() && legacy->contains("game_id");
        if (db_record && match->contains("lutris-game-id"))
          changed_route = match->value("catalog-launch",json(nullptr)) != row.at("launch") ||
            !field_text(*match,"cmd").empty() || match->value("detached",json::array()) != json::array({lutris_numeric_command(*legacy)});
#ifdef __linux__
        if (local)
          changed_route = match->value("catalog-launch",json(nullptr)) != row.at("launch") ||
            field_text(*match,"cmd") != local_games::command(field_text(row.at("launch"),"target")) ||
            match->value("detached",json::array()) != json::array();
        if (p.store == "eden" && p.info.at("api") == 6)
          changed_route = match->value("catalog-launch",json(nullptr)) != row.at("launch") ||
            field_text(*match,"cmd") != eden_command(field_text(row.at("launch"),"target")) ||
            match->value("detached",json::array()) != json::array();
#endif
        const bool previous_lutris = db_record && !match->contains("lutris-game-id") &&
          field_text(*match,"catalog-source-id") == id && field_text(*match,"catalog-record-id") == "lutris:" + field_text(*legacy,"slug");
        const bool ambiguous_lutris = db_record && (match->contains("lutris-game-id") ?
          !owned : !legacy->value("unique_slug",false));
        if (ambiguous_lutris || count != 1 || std::count_if(saved.begin(),saved.end(),[&](const auto &app){ return field_text(app,"uuid") == uuid; }) != 1 ||
            !game_artwork::is_valid_uuid(uuid) || !s.visible(*match) ||
            (!owned && !previous_lutris && !field_text(*match,"catalog-source-id").empty()) ||
            changed_route)
          decision = "unavailable";
        else {
          const auto file = eden_files->find(record);
          const bool replaced = file != eden_files->end() && match->value(local ? "catalog-local-game" : "catalog-eden-file",json(nullptr)) != file->second;
          decision = owned && !replaced ? "linked" : "link";
          row["saved_uuid"] = uuid;
          row["saved_name"] = field_text(*match,"name");
          json routes = json::array();
          if (const auto cmd = field_text(*match,"cmd"); !cmd.empty()) routes.push_back(cmd);
          if (auto detached = match->find("detached"); detached != match->end() && detached->is_array())
            for (const auto &route : *detached) if (route.is_string()) routes.push_back(route);
          row["saved_routes"] = std::move(routes);
        }
      }
      if (id=="rom-folders" && local && !row.at("legacy").value("readable",false)) decision="unavailable";
      if (decision != "unavailable") {
        const auto platform = reviewed_heroic_platform(row,match);
        if (!platform.empty()) {
          row["reviewed_platform"] = platform;
          if (decision == "linked") decision = "refresh-platform";
        }
      }
      row["decision"] = decision;
      row["review"] = digest(json::array({p.info.at("digest"),s.revision,row,match ? *match : json(nullptr)}).dump());
    }
    return {{"records",candidates},{"input_state",input},{"warnings",warnings},{"revision",s.revision}};
  }

  inline json source_library(const state &s, const json &rows) {
    json connected = json::array(), visibility = json::array();
    std::set<std::string> owners;
    for (const auto &[id,p] : s.packages) {
      if (p.info.at("kind") != "source" || !p.active()) continue;
      // The batch scanner consumes sources with a validated launcher store.
      connected.push_back({{"id",id},{"name",p.info.at("name")},{"digest",p.info.at("digest")},{"batch",!p.store.empty() && p.store != "eden" && p.info.at("api") != 9}});
    }
    for (const auto &[id,uuids] : s.hidden) owners.insert(id);
    for (const auto &app : rows) {
      const auto id = field_text(app,"catalog-source-id");
      if (valid_id(id) && !field_text(app,"catalog-record-id").empty()) owners.insert(id);
    }
    for (const auto &id : owners) {
      const auto p = s.packages.find(id);
      json row = {{"id",id},{"name",id},{"hidden",s.hidden.contains(id)}};
      if (p != s.packages.end()) {
        row["name"] = p->second.info.at("name");
        row["digest"] = p->second.info.at("digest");
      }
      visibility.push_back(std::move(row));
    }
    return {{"connected",connected},{"visibility",visibility},{"revision",s.revision}};
  }

  inline json hide_preview(const state &s,const json &apps,const std::string &id) {
    json rows = json::array();
    for (const auto &app : apps) {
      if (field_text(app,"catalog-source-id") != id || field_text(app,"catalog-record-id").empty() || !s.visible(app)) continue;
      const auto uuid = field_text(app,"uuid");
      require(game_artwork::is_valid_uuid(uuid) && std::count_if(apps.begin(),apps.end(),[&](const auto &app){
        return field_text(app,"uuid") == uuid; }) == 1,"A linked game has no unique saved identity");
      rows.push_back({{"uuid",uuid},{"name",field_text(app,"name")}});
    }
    return {{"games",rows},{"revision",s.revision},{"review",digest(json::array({id,s.revision,rows}).dump())}};
  }

  // The caller serializes this operation with app saves and permission changes.
  // On a refusal the original tree and both files remain intact.
  template<class Homes, class SteamRoute, class Append>
  json confirm_source(const state &s,const json &body,json &tree,Homes homes,SteamRoute steam_route,Append append,
                      const source_observer &observe = {}, reviewed_art_homes *art_homes = nullptr) {
    const auto id = label(body.at("id"),64), record = label(body.at("record_id"),256);
    require(body.at("revision") == s.revision, "Source permissions changed. Review again.");
    auto &apps = tree.at("apps");
    std::map<std::string,json> eden_files;
    const auto review = review_source(s,id,apps,homes,observe,&eden_files,art_homes);
    for (const auto &row : review.at("records")) {
      if (row.at("record_id") != record) continue;
      require(body.at("review") == row.at("review"), "The game or saved match changed. Review again.");
      if (body.at("action") == "link") {
        require(row.at("decision") == "link" || row.at("decision") == "refresh-platform", "This saved game cannot be linked");
        for (auto &app : apps) if (app.at("uuid") == row.at("saved_uuid")) {
          app["catalog-source-id"] = id;
          app["catalog-record-id"] = record;
          if (const auto file = eden_files.find(record); file != eden_files.end())
            app[s.packages.at(id).info.at("api")==9 ? "catalog-local-game" : "catalog-eden-file"] = file->second;
          if (row.contains("reviewed_platform")) app["heroic-platform"] = row.at("reviewed_platform");
          return {{"uuid",app.at("uuid")},{"name",app.at("name")}};
        }
      } else {
        require(body.at("action") == "confirm-import" && row.at("decision") == "import", "This game cannot be imported");
        json app;
#ifdef __linux__
        if (s.packages.at(id).info.at("api") == 9) {
          const auto &binding = eden_files.at(record);
          const auto target = field_text(row.at("launch"),"target");
          const auto roots=homes();
          require(!roots.empty(),"The player's home is unavailable.");
          local_games::validate_or_launch(binding,target,roots.front(),false);
          app = {{"name",row.at("title")},{"source","catalog"},{"catalog-launch",row.at("launch")},{"catalog-local-game",binding},
                 {"cmd",local_games::command(target)},{"detached",json::array()},{"auto-detach",id=="linux-game-shortcuts"},
                 {"game-category","game"},{"wait-all",true},{"exit-timeout",5}};
          if (id=="rom-folders") app["catalog-rom"]={{"system",row.at("legacy").at("system")},{"edition",row.at("legacy").at("edition")}};
        } else if (id == "eden" && s.packages.at(id).info.at("api") == 6) {
          const auto &binding = eden_files.at(record);
          const auto target = field_text(row.at("legacy"),"identity");
          (void)eden_saved_arguments(binding,target);
          app = {{"name",row.at("title")},{"source","catalog"},{"catalog-launch",row.at("launch")},
                 {"catalog-eden-file",binding},{"cmd",eden_command(target)},{"detached",json::array()},
                 {"game-category","game"},{"auto-detach",false},{"wait-all",true},{"exit-timeout",5}};
        } else
#endif
        if (row.contains("legacy")) {
          app = launcher_app(row.at("legacy"),steam_route);
        } else {
          // The approved desktop ID uses only positive-grammar ASCII. The host
          // owns the fixed dispatcher, and the package cannot select a command.
          app = {{"name",row.at("title")},{"source","catalog"},{"catalog-launch",row.at("launch")},
                 {"cmd",""},{"detached",json::array({desktop_command(row.at("launch"))})},
                 {"game-category","game"},{"auto-detach",true},{"wait-all",true},{"exit-timeout",5}};
        }
        app["catalog-source-id"] = id;
        app["catalog-record-id"] = record;
        append(tree,app);
        return {{"uuid",app.at("uuid")},{"name",app.at("name")}};
      }
    }
    throw std::invalid_argument("This source record is unavailable. Review again.");
  }
} // namespace library_catalog
