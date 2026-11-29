// Fixed Linux game source locations and installation checks. A package supplies no paths or executables.
#pragma once

#include "library_catalog.h"
#ifdef __linux__
#include <cstdlib>
#include <limits>
#include <sstream>

namespace library_catalog {
  inline bool linux_source_text(const std::string &value,size_t limit) {
    if (!contract::display_text(value,limit)) return false;
    try { (void)json(value).dump(); }
    catch (const json::type_error &) { return false; }
    return true;
  }
  inline bool installed_source_program(const fs::path &home, const std::string &install, const std::string &id,
                                       size_t path_entries = std::numeric_limits<size_t>::max()) {
    const auto program = install == "native" ? id : "flatpak";
    std::istringstream paths(std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin");
    bool executable = false;
    for (std::string dir; path_entries && std::getline(paths,dir,':'); --path_entries) {
      const fs::path binary = fs::path(dir)/program;
      struct stat st {};
      if (fs::path(dir).is_absolute() && !::stat(binary.c_str(),&st) && S_ISREG(st.st_mode) && !::access(binary.c_str(),X_OK)) {
        executable = true;
        break;
      }
    }
    if (!executable || install == "native") return executable;
    const char *app = nullptr;
    if (id == "eden") app = "dev.eden_emu.eden";
    else if (id == "lutris") app = "net.lutris.Lutris";
    else if (id == "heroic") app = "com.heroicgameslauncher.hgl";
    else return false;
    for (const auto &root : {home/".local/share/flatpak",fs::path("/var/lib/flatpak")}) {
      if (!root.is_absolute()) continue;
      struct stat st {};
      if (!::stat((root/"app"/app/"current/active/metadata").c_str(),&st) && S_ISREG(st.st_mode)) return true;
    }
    return false;
  }

  inline fs::path source_xdg_root(const fs::path &home,const char *key,const fs::path &fallback) {
    const char *user_home=std::getenv("HOME"), *setting=std::getenv(key);
    if (!user_home || home!=user_home || !setting || !*setting) return home/fallback;
    const fs::path configured(setting);
    if (!configured.is_absolute()) return home/fallback; // XDG ignores relative paths.
    const auto rel=configured.lexically_relative(home);
    require(configured==configured.lexically_normal() && !rel.empty() && *rel.begin()!=".." && *rel.begin()!=".",
            "The launcher's custom XDG location is outside the supported user directory.");
    return configured;
  }
} // namespace library_catalog
#endif
