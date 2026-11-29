#pragma once

#include "library_catalog.h"
#include "process.h"
#ifdef __linux__
  #include "platform/linux/executable_path.h"
#endif

namespace library_catalog {
  // The caller holds the ordinary Library inventory lock during a change. The
  // registry compares the reviewed revision again when committing the selection.
  inline json mangohud_games(registry &catalog, const json &body, const std::vector<proc::ctx_t> &published) {
    const auto policy = catalog.snapshot();
    const auto *tool = policy->mangohud_tool();
    json result = {{"state", tool ? tool->status() : "missing"}, {"revision", policy->revision}, {"games", json::array()}};
    const bool change = body.at("action") == "mangohud-set";
    require(policy->error.empty(), "Plugin status is unavailable.");
    if (!tool || !tool->active()) {
      require(!change, "Install MangoHud and grant access before choosing a game.");
      return result;
    }
#ifdef __linux__
    result["host_command_found"] = !platf::linux_util::find_executable_in_path("mangohud").empty();
#endif
    const auto uuid = body.value("uuid", std::string{});
    if (change || body.contains("uuid")) require(game_artwork::is_valid_uuid(uuid), "Choose a saved game.");
    for (const auto &app : published) {
      if ((!uuid.empty() && app.uuid != uuid) || !policy->visible_uuid(app.uuid) ||
          !game_artwork::is_valid_uuid(app.uuid)) continue;
      const bool eligible = proc::can_use_mangohud_tool(app);
      if (!eligible && uuid.empty()) continue;
      bool selected = policy->requests_mangohud(app.uuid);
      if (change) {
        require(eligible, "This game uses its own overlay setting or cannot use MangoHud.");
        selected = body.at("enabled").get<bool>();
        catalog.set_mangohud(body.at("revision").get<uint64_t>(), uuid, selected);
        result["revision"] = catalog.snapshot()->revision;
      }
      result["games"].push_back({{"uuid", app.uuid}, {"name", app.name}, {"source", app.source}, {"eligible", eligible},
                                 {"selected", selected}, {"custom", app.env_vars.contains("MANGOHUD")}});
      if (!uuid.empty()) break;
    }
    require(!change || !result.at("games").empty(), "The selected game is no longer published.");
    return result;
  }
}
