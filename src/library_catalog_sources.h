#pragma once

#include "game_library_scanner.h"
#include "library_catalog.h"

namespace library_catalog {
  inline game_library::heroic_sources_t permitted_heroic_sources(const state &s) {
    game_library::heroic_sources_t sources;
    for (const auto &[store, install] : game_library::all_heroic_sources()) {
      if (s.allows(store, game_library::heroic_install_name(install))) sources.emplace(store, install);
    }
    return sources;
  }

  // Even pre-catalog entries can have just an exact historical command. Do not
  // infer ownership from the editable display name or take over a launcher tile.
  inline bool same_heroic_game(const json &app, const game_library::heroic_game_t &game) {
    if (!app.is_object()) return false;
    if (heroic_source(field_text(app, "source")) && field_text(app, "heroic-store") == game.store &&
        field_text(app, "heroic-app-name") == game.app_name) return true;
    const auto candidates = game_library::heroic_launch_commands(game.store, game.app_name);
    const auto matches = [&](const json &value) {
      return value.is_string() && std::find(candidates.begin(), candidates.end(), value.get_ref<const std::string &>()) != candidates.end();
    };
    if (auto cmd = app.find("cmd"); cmd != app.end() && matches(*cmd)) return true;
    auto detached = app.find("detached");
    return detached != app.end() && detached->is_array() && std::any_of(detached->begin(), detached->end(), matches);
  }

  inline json heroic_row(const game_library::heroic_game_t &entry, bool already_imported) {
    json game {{"name", entry.name}, {"app_name", entry.app_name}, {"store", entry.store}, {"runner", entry.runner},
               {"install", game_library::heroic_install_name(entry.install)}, {"cmd", entry.command}, {"source", "heroic"},
               {"already_imported", already_imported}};
    if (!entry.poster_url.empty()) game["poster_url"] = entry.poster_url;
    if (!entry.hero_url.empty()) game["hero_url"] = entry.hero_url;
    if (!entry.platform.empty()) game["platform"] = entry.platform;
    if (!entry.runtime.empty()) game["runtime"] = entry.runtime;
    if (!entry.runtime_name.empty()) game["runtime_name"] = entry.runtime_name;
    return game;
  }
}  // namespace library_catalog
