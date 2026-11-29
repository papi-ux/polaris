// API 5 reads only the host-defined Heroic registration and store cache files.
#pragma once

#include "library_catalog_sources.h"

namespace library_catalog {
  inline bool heroic_not_dlc(const json &row, bool required = false) {
    const auto marker = row.find("is_dlc");
    return marker == row.end() ? !required : *marker == false;
  }

  template<class Read, class Add, class Report>
  void discover_heroic_store(const heroic_store_files &files, const std::string &install, std::string &status,
                             Read read, Add add, Report report) {
    const std::string store = files.store;
    const bool epic = store == "epic", gog = store == "gog";
    const auto runner = game_library::heroic_runner_for_store(store);
    const auto load = [&](const char *path, const char *list) -> json {
      try {
        auto doc = parse(read(path));
        require(doc.is_object(), "Invalid Heroic metadata object");
        if (list) {
          auto rows = doc.find(list);
          require(rows != doc.end() && rows->is_array() && rows->size() <= 4096, "Invalid Heroic record list");
          status = "available";
          return std::move(*rows);
        }
        require(doc.size() <= 4096, "Oversized Heroic installed library");
        status = "available";
        return doc;
      } catch (const std::exception &error) {
        report(error);
        return nullptr;
      }
    };

    // An installed Legendary record takes precedence over its cached display data.
    // GOG membership and cached display data must agree on the same application ID.
    std::map<std::string, std::string> membership;
    std::set<std::string> occupied, disputed;
    std::map<std::string, game_library::heroic_game_t> games;
    const auto accept = [&](const std::string &id, const json &row, const std::string &platform) {
      const auto title = field_text(row, "title");
      if (id.size() > 256 || !contract::display_text(title, 256)) return;
      auto game = game_library::heroic_game_from_metadata(id, store, runner, install);
      if (!game) return;
      game->name = title;
      game->platform = platform;
      auto [previous, inserted] = games.try_emplace(id, std::move(*game));
      if (!inserted && (previous->second.name != title || previous->second.platform != platform)) disputed.insert(id);
    };
    if (epic) {
      const auto installed = load(files.installed, nullptr);
      for (const auto &[id, row] : installed.items()) {
        if (id.empty() || id.size() > 256 || !game_library::is_heroic_app_name_safe(id)) continue;
        occupied.insert(id);
        if (!row.is_object() || field_text(row,"app_name") != id || !heroic_not_dlc(row, true) ||
            (row.contains("runner") && field_text(row,"runner") != runner)) continue;
        const auto nested = row.find("install");
        auto platform = nested != row.end() && nested->is_object() ? field_text(*nested,"platform") : std::string{};
        if (platform.empty()) platform = field_text(row,"platform");
        accept(id, row, game_library::normalize_heroic_platform(platform, row.contains("is_linux_native") && row.at("is_linux_native") == true));
      }
    } else if (gog) {
      const auto installed = load(files.installed, "installed");
      // A cache on its own describes owned games and cannot establish installation.
      if (installed.is_null()) return;
      for (const auto &row : installed) {
        if (!row.is_object()) continue;
        const auto id = field_text(row,"appName");
        if (id.size() > 256 || !game_library::is_heroic_app_name_safe(id)) continue;
        if (!heroic_not_dlc(row,true)) { disputed.insert(id); continue; }
        const auto platform = game_library::normalize_heroic_platform(field_text(row,"platform"),false);
        const auto [existing, inserted] = membership.try_emplace(id,platform);
        if (!inserted && existing->second != platform) disputed.insert(id);
      }
    }

    const auto library = load(files.library, files.list);
    for (const auto &row : library) {
      if (!row.is_object()) continue;
      const auto id = field_text(row,"app_name");
      if (id.size() > 256 || !game_library::is_heroic_app_name_safe(id) || occupied.contains(id)) continue;
      if (gog && !membership.contains(id)) continue;
      const auto details = row.find("install");
      if (details == row.end() || !details->is_object()) continue;
      if ((row.contains("runner") || (!gog && !epic)) && field_text(row,"runner") != runner) continue;
      if ((!gog && (!row.contains("is_installed") || row.at("is_installed") != true)) ||
          !heroic_not_dlc(row) || !heroic_not_dlc(*details, epic || gog)) {
        disputed.insert(id);
        continue;
      }
      auto platform = field_text(*details,"platform");
      if (epic && platform.empty()) platform = field_text(row,"platform");
      const bool linux_native = epic && row.contains("is_linux_native") && row.at("is_linux_native") == true;
      accept(id, row, gog ? membership.at(id) : game_library::normalize_heroic_platform(platform,linux_native));
    }
    bool conflict = false;
    for (const auto &[id, game] : games) {
      if (disputed.contains(id)) conflict = true;
      else add(game);
    }
    if (conflict) report(std::invalid_argument("Conflicting Heroic records were omitted"));
  }
}  // namespace library_catalog
