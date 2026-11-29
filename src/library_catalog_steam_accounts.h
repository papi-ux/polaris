// A Steam account authorizes just the selected game's role filenames under one grid.
#pragma once

#include "library_catalog_steam_folders.h"

namespace library_catalog {
  inline fs::path steam_installation_path(const fs::path &home, std::string_view installation) {
    require(installation == "native" || installation == "flatpak", "Choose a Steam installation.");
    return home / (installation == "native" ? ".local/share/Steam" : ".var/app/com.valvesoftware.Steam/.local/share/Steam");
  }

#ifdef __linux__
  inline std::shared_ptr<catalog_fd> open_steam_art_grid(const fs::path &home, const steam_art_account &a,
                                                         std::string &binding, const source_observer &observe) {
    require(valid_steam_account(a.number), "Invalid Steam account folder.");
    const auto root = steam_installation_path(home,a.installation);
    const auto path = root / "userdata" / a.number / "config/grid";
    if (observe) observe(path);
    auto grid = std::make_shared<catalog_fd>();
    grid->fd = open_catalog_path(path,true);
    binding = digest(json::array({root.generic_string(),a.installation,a.number,steam_directory_identity(grid->fd)}).dump());
    return grid;
  }

  inline std::shared_ptr<catalog_fd> approved_steam_art_grid(const fs::path &home, const package &p,
                          const std::string &installation, const source_observer &observe) {
    if (!p.active() || !p.info.contains("steam_account_artwork") ||
        !p.steam_account || p.steam_account->installation != installation) return {};
    try {
      std::string binding;
      auto grid = open_steam_art_grid(home,*p.steam_account,binding,observe);
      if (binding == p.steam_account->binding) return grid;
    } catch (const std::exception &) { /* Disconnected or replaced. Keep the saved artwork. */ }
    return {};
  }

  template<class Homes>
  json manage_steam_art_accounts(registry &catalog, const json &body, Homes homes, const source_observer &observe) {
    const auto action = field_text(body,"action");
    require(field_text(body,"id") == "steam", "Choose the Steam source.");
    auto policy = catalog.snapshot();
    auto entry = policy->packages.find("steam");
    require(policy->error.empty() && entry != policy->packages.end() && entry->second.active() &&
            entry->second.info.contains("steam_account_artwork"), "Connect the new Steam source first.");
    const auto selection = [](const package &p) -> json {
      if (!p.steam_account) return nullptr;
      return {{"installation",p.steam_account->installation},{"number",p.steam_account->number}};
    };
    if (action == "steam-art-status") {
      only_keys(body,{"action","id"});
      return {{"revision",policy->revision},{"selected",selection(entry->second)}};
    }
    if (action == "remove-steam-art-account") {
      only_keys(body,{"action","id","revision"});
      require(entry->second.steam_account.has_value(), "Steam account artwork is already off.");
      catalog.set_steam_account(body.at("revision"),std::nullopt);
      return {{"revision",catalog.snapshot()->revision},{"selected",nullptr}};
    }
    const auto install = field_text(body,"installation");
    require(install == "native" || install == "flatpak", "Choose Native Steam or Flatpak Steam.");
    const bool list = action == "steam-art-accounts";
    if (list) only_keys(body,{"action","id","installation"});
    else {
      only_keys(body,{"action","id","installation","number","choice","revision"});
      require(action == "approve-steam-art-account" && body.at("revision") == policy->revision,
              "Steam access changed. Show the accounts again.");
    }
    const auto roots = homes();
    require(!roots.empty() && roots.front().is_absolute(), "The player's Steam installation is unavailable.");
    const auto &home = roots.front();
    const auto userdata = steam_installation_path(home,install)/"userdata";
    json rows = json::array();
    bool available = false;
    std::string choice;
    try {
      if (observe) observe(userdata);
      catalog_fd parent {open_catalog_path(userdata,true)};
      const auto identity = steam_directory_identity(parent.fd);
      for (const auto &number : catalog_directory_names_at(parent.fd,256)) {
        if (!valid_steam_account(number)) continue;
        struct stat info {};
        if (::fstatat(parent.fd,number.c_str(),&info,AT_SYMLINK_NOFOLLOW) || !S_ISDIR(info.st_mode)) continue;
        const auto receipt = digest(json::array({policy->profile.generic_string(),entry->second.info.at("digest"),
                         policy->revision,install,identity,number,info.st_dev,info.st_ino}).dump());
        rows.push_back({{"number",number},{"choice",receipt}});
        if (!list && number == field_text(body,"number")) choice = receipt;
      }
      available = true;
    } catch (const std::system_error &) { /* An ordinary unavailable installation is a valid checking result. */ }
    if (!list) {
      require(!choice.empty() && field_text(body,"choice") == choice, "This account changed. Show the accounts again.");
      steam_art_account a {install,field_text(body,"number"),{}};
      try { (void)open_steam_art_grid(home,a,a.binding,observe); }
      catch (const std::exception &) { throw std::invalid_argument("This account has no readable Steam custom artwork folder."); }
      catalog.set_steam_account(policy->revision,std::move(a));
      policy = catalog.snapshot();
    }
    return {{"revision",policy->revision},{"installation",install},{"available",available},
            {"accounts",std::move(rows)},{"selected",selection(policy->packages.at("steam"))}};
  }
#endif
} // namespace library_catalog
