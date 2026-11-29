// Request handling shared by the authenticated host routes and isolated catalog fixtures.
#pragma once

#include "library_catalog_native_art.h"
#include "library_catalog_presence.h"
#include "library_catalog_review.h"

namespace library_catalog {
  struct library_entry {
    std::string uuid, name;
    bool utility;
    json saved = json::object();
    media_posters configured_posters = std::nullopt;
    bool configured_poster = false;  // A saved custom path stays reserved even when its file is offline.
    std::optional<std::string> launcher;
  };

  template<class MetadataMatch>
  void project_apps(json &tree, const state &s, MetadataMatch match_for) {
    auto apps = tree.find("apps");
    if (apps == tree.end() || !apps->is_array()) return;
    if (!s.hidden.empty() || !s.error.empty())
      apps->erase(std::remove_if(apps->begin(), apps->end(), [&](const auto &app) { return !s.visible(app); }), apps->end());
    for (auto &app : *apps) if (app.is_object()) { app.erase("catalog-eden-file"); app.erase("catalog-local-game"); }
    if (s.order.empty()) return;
    for (auto &app : *apps) {
      if (!app.is_object()) continue;
      const auto uuid = field_text(app, "uuid");
      const auto fields = metadata_gaps(s, uuid, field_text(app, "name"), saved_metadata(app), match_for(uuid));
      if (!fields.empty()) app["catalog_metadata"] = fields;
    }
  }

  template<class ReadApps, class FindEntry, class Homes>
  json request(registry &catalog, const json &body, const fs::path &appdata, ReadApps read_apps, FindEntry find_entry, Homes homes,
               const source_observer &observe = {}) {
    const auto action = body.at("action").get<std::string>();
    const auto list = [&] {
      const auto snapshot = catalog.snapshot();
      auto result = catalog.listing(*snapshot, action == "browse");
      if (action == "browse" && body.value("launcher_presence", false)) add_launcher_presence(result.at("available"), *snapshot);
      return result;
    };
    if (action == "list" || action == "browse") return list();
    if (action == "repository-remove") {
      only_keys(body,{"action","source_id","revision"});
      catalog.edit_repository(body);
      return catalog.listing(*catalog.snapshot(),true);
    }
    if (action == "inspect" && body.contains("installed")) {
      only_keys(body,{"action","installed"});
      const auto current = catalog.snapshot();
      const auto found = current->packages.find(label(body.at("installed"),64));
      require(found != current->packages.end(), "This plugin is no longer installed.");
      return {{"candidate",found->second.info}};
    }
    if (action == "inspect") return {{"candidate", catalog.candidate(body).info}};
    if (action == "media" || action == "media-preview" || action == "media-save") {
      const auto uuid = body.at("uuid").get<std::string>();
      require(game_artwork::is_valid_uuid(uuid), "Choose a published game");
      // libraryCatalog keeps the inventory lock throughout Save, including visibility
      // and catalog checks. Resolve the game before acquiring the artwork cache lock.
      const auto current = catalog.snapshot();
      const auto entry = find_entry(uuid);
      require(entry && entry->uuid == uuid, "Game is hidden or unavailable");
      const auto access = [&]() -> json {
        const auto view = read_media(appdata,*current,uuid,entry->name,entry->utility,entry->configured_posters,{},entry->launcher);
        if (action == "media") {
          auto online = json::array();
          if (view.lookup) for (const auto &[id,p] : current->packages) {
            if (p.active() && p.info.contains("provider"))
              online.push_back({{"id",id},{"name",p.info.at("name")},{"digest",p.info.at("digest")},{"roles",p.info.at("roles")},
                                {"set_review", !entry->utility && p.info.at("provider") == "steamgriddb"}});
          }
          return {{"media_version",1},{"revision",current->revision},{"media_revision",view.revision},{"online_providers",std::move(online)},
            {"assets",view.manifest.at("assets")},{"configured_poster",entry->configured_poster},
            {"provider_lookup",view.lookup},{"candidates",media_candidates(*current,view.lookup)}};
        }
        require(body.at("revision") == current->revision && body.at("media_revision") == view.revision,
                "Artwork or provider access changed. Review again.");
        const auto role = body.at("role").get<std::string>();
        const auto kind = game_artwork::parse_kind(role);
        require(kind.has_value(), "Unsupported artwork role");
        const auto choice = body.at("choice").get<std::string>();
        std::optional<media_image> selected;
        if (choice == "provider") {
          selected = media_provider_image(*current,body,role,view.lookup);
          if (action == "media-preview") return {{"asset",selected->credit},{"mime_type",selected->mime},{"image",media_base64(selected->bytes)}};
        } else if (action == "media-preview") {
          require(choice == "current" || choice == "automatic", "Unknown artwork preview");
          if (choice == "current") return media_preview(current_media_image(*current,view,role));
          const auto automatic = read_media(appdata,*current,uuid,entry->name,entry->utility,entry->configured_posters,role,entry->launcher);
          const auto image = current_media_image(*current,automatic,role);
          auto preview = media_preview(image);
          preview["automatic_review"] = automatic_review(role,image);
          return preview;
        } else if (choice == "local") {
          auto bytes = decode64(body.at("image").get<std::string>(), max_package);
          validate_png(bytes);
          selected = media_image{std::move(bytes),"image/png",{{"selection","local"}}};
        } else {
          require(choice == "automatic" && view.manifest.at("assets").contains(role) &&
                  view.manifest.at("assets").at(role).at("source") == "override", "No manual image to reset");
          const auto automatic = read_media(appdata,*current,uuid,entry->name,entry->utility,entry->configured_posters,role,entry->launcher);
          require(body.at("automatic_review") == automatic_review(role,current_media_image(*current,automatic,role)),
                  "Automatic artwork changed. Review again.");
        }
        write_media_role(appdata,uuid,*kind,selected);
        const auto saved = read_media(appdata,*current,uuid,entry->name,entry->utility,entry->configured_posters,{},entry->launcher);
        return {{"media_version",1},{"media_revision",saved.revision}};
      };
      if (action == "media-save") {
        auto lock = game_artwork::acquire_artwork_cache_write_lock();
        return access();
      }
      auto lock = game_artwork::acquire_artwork_override_read_lock();
      return access();
    }
    const auto s = catalog.snapshot();
#ifdef __linux__
    if (action == "steam-art-saved-games" || action == "refresh-steam-art-game")
      return native_art::saved_steam_art(*s,body,read_apps(),homes,appdata,observe);
    if (action == "steam-art-status" || action == "steam-art-accounts" ||
        action == "approve-steam-art-account" || action == "remove-steam-art-account")
      return manage_steam_art_accounts(catalog,body,homes,observe);
    if (action == "rom-folders" || action == "browse-rom-folders" || action == "add-rom-folder" || action == "remove-rom-folder") {
      const auto roots=homes();
      require(!roots.empty(),"The player's home is unavailable.");
      return local_games::manage_folders(catalog,body,roots.front());
    }
#endif
    if (action == "steam-folders" || action == "approve-steam-folder" || action == "remove-steam-folder")
      return manage_steam_folders(catalog,body,homes,observe);
    if (action == "library-sources") return source_library(*s,read_apps());
    if (action == "discover") return review_source(*s,label(body.at("id"),64),read_apps(),homes,observe);
    if (action == "preview-hide" || action == "hide") {
      const auto id = label(body.at("id"),64);
      const auto preview = hide_preview(*s,read_apps(),id);
      if (action == "preview-hide") return preview;
      require(body.at("review") == preview.at("review"), "The hide preview changed. Review again.");
      std::set<std::string> uuids;
      for (const auto &game : preview.at("games")) uuids.insert(field_text(game,"uuid"));
      catalog.change(body,uuids);
      return list();
    }
    if (action == "diagnose") {
      const auto id = body.at("id").get<std::string>();
      const auto it = s->packages.find(id);
      require(it != s->packages.end() && it->second.info.at("kind") == "source" && it->second.active(), "Source access is unavailable");
      if (it->second.info.at("api") == 9) {
        const auto review=review_source(*s,id,read_apps(),homes,observe);
        return {{"input_state",review.at("input_state")},{"warnings",review.at("warnings")}};
      }
      if (it->second.info.at("api") == 2) {
        portable_proposals(*s,id,it->second,observe);
        return {{"input_state","available"}};
      }
      return {{"input_state", discover_sources(*s,json::array(),homes,observe, {it->second.store}).at("source_inputs").at(id)}};
    }
    if (action == "run") {
      const auto id = body.at("id").get<std::string>();
      const auto p = s->packages.find(id);
      require(p != s->packages.end() && p->second.active() && !p->second.group_by.empty(),
              "The tool is missing, disabled, or lacks summary access");
      return {{"result", summary(*s, id, read_apps())}};
    }
    if (action == "artwork" || action == "match") {
      const auto uuid = body.at("uuid").get<std::string>();
      require(game_artwork::is_valid_uuid(uuid), "Choose a published game");
      const auto app = find_entry(uuid);
      require(app.has_value(), "Game is hidden or unavailable");
      if (action == "artwork") {
        require(game_artwork::recover_interrupted_artwork_override(appdata, uuid), "Artwork unavailable");
        auto lock = game_artwork::acquire_artwork_override_read_lock();
        return {{"manifest", artwork_manifest(appdata, *s, uuid, app->name, app->utility, app->launcher, app->configured_posters)},
                {"providers", match_options(*s, uuid)}, {"metadata", metadata_gaps(*s, uuid, app->name, app->saved, {!app->utility, app->launcher})}, {"revision", s->revision}};
      }
    }
    catalog.change(body);
    return list();
  }
}  // namespace library_catalog
