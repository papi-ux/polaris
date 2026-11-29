// Presence hints are only for optional offers in the pinned Polaris catalog.
#pragma once

#include "library_catalog_linux_inputs.h"

namespace library_catalog {
  inline void add_launcher_presence(json &offers, const state &saved) {
#ifdef __linux__
    if (!saved.error.empty()) return;
    const auto *home = std::getenv("HOME");
    const fs::path user_home(home ? home : "");
    for (auto &offer : offers) {
      if (offer.value("repository_kind", "") != "polaris" || offer.at("kind") != "source" || offer.at("compatible") != true) continue;
      const auto &id = offer.at("id").get_ref<const std::string &>();
      if (saved.packages.contains(id) || (id != "steam" && id != "heroic-epic" && id != "lutris" && id != "eden")) continue;
      const auto program = id == "heroic-epic" ? "heroic" : id;
      // Only stat named executables on the first 16 PATH entries and known Flatpak
      // metadata markers. Steam's approved package reads native libraries only.
      if (installed_source_program(user_home, "native", program, 16)) offer["launcher_presence"] = "native";
      else if (id != "steam" && installed_source_program(user_home, "flatpak", program, 16)) offer["launcher_presence"] = "flatpak";
    }
#endif
  }
}  // namespace library_catalog
