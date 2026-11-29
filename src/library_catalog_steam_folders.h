// Optional API 4 capability. A package cannot supply a directory, file pattern or path.
#pragma once
#include "library_catalog_kv1.h"
#ifdef __linux__
#include <linux/stat.h>
#endif

namespace library_catalog {
  using source_observer = std::function<void(const fs::path &)>;
  struct steam_folder {
    std::string id, label, location, root_identity, binding;
    fs::path path;
    bool unavailable = true;
#ifdef __linux__
    std::shared_ptr<catalog_fd> root, manifests;
#endif
  };

  inline std::map<std::string,json> steam_registrations(std::string_view bytes) {
    std::map<std::string,json> entries;
    read_kv1(bytes,[&](const auto &parents,const auto &key,const std::string *value) {
      require(parents.front() == "libraryfolders" || parents.front() == "LibraryFolders", "Invalid Steam folder registry");
      const auto numeric = [](const std::string &s) {
        return !s.empty() && s.size() <= 5 && s != "0" && s.front() != '0' &&
               s.find_first_not_of("0123456789") == std::string::npos;
      };
      if (parents.size() == 1 && numeric(key)) {
        require(entries.size() < 64 && !entries.contains(key), "Invalid or duplicate Steam folder registration");
        entries[key] = json::object();
        if (value) entries[key]["path"] = *value;
      } else if (parents.size() == 2 && numeric(parents[1]) && (key == "path" || key == "contentid")) {
        auto &row = entries.at(parents[1]);
        require(value && !row.contains(key), "Ambiguous Steam folder registration");
        row[key] = *value;
      }
    });
    return entries;
  }

#ifdef __linux__
  // Never rely on a pathname or mutable timestamp as the identity of an approved volume.
  inline std::string steam_directory_identity(int fd) {
    struct statx info {};
    constexpr unsigned required = STATX_TYPE | STATX_INO | STATX_BTIME | STATX_MNT_ID;
    require(::statx(fd,"",AT_EMPTY_PATH | AT_NO_AUTOMOUNT,required,&info) == 0 &&
            (info.stx_mask & required) == required && S_ISDIR(info.stx_mode),
            "This volume cannot supply a stable directory identity");
    return digest(json::array({info.stx_dev_major,info.stx_dev_minor,info.stx_mnt_id,info.stx_ino,
                              info.stx_btime.tv_sec,info.stx_btime.tv_nsec}).dump());
  }

  inline bool safe_steam_folder(const fs::path &path) {
    if (!path.is_absolute() || path.filename().empty() || path == path.root_path() || path != path.lexically_normal()) return false;
    try {
      // Unlike repository JSON, VDF strings have not been checked for UTF-8.
      (void)json(path.native()).dump();
    } catch (const json::type_error &) { return false; }
    for (const auto &part : path) {
      if (part == "." || part == ".." || part == "com.valvesoftware.Steam" ||
          !contract::display_text(part.native(),255)) return false;
    }
    const auto first = *path.relative_path().begin();
    return first != "proc" && first != "dev" && first != "sys";
  }

  inline bool open_steam_manifests(steam_folder &folder,const source_observer &observe) {
    if (!folder.root) return false;
    if (observe) observe(folder.path/"steamapps");
    auto fd = std::make_shared<catalog_fd>();
    fd->fd = ::openat(folder.root->fd,"steamapps",O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd->fd < 0) return false;
    try {
      const auto child = steam_directory_identity(fd->fd);
      folder.binding = folder.root_identity + child;
      folder.manifests = std::move(fd);
      return true;
    } catch (const std::exception &) { return false; }
  }
#endif

  struct steam_folder_inventory {
    std::map<std::string,steam_folder> rows;
    state::folder_bindings stale;
    bool registry_read = false;
  };

  inline steam_folder_inventory checked_steam_folders(const state &s,const package &p,const std::vector<fs::path> &homes,
                                                      bool manage,const source_observer &observe) {
    steam_folder_inventory inventory;
    require(p.active() && p.info.contains("library_folders"), "Connect Steam and grant folder access first");
    inventory.stale = p.steam_folders;
    if (!manage && inventory.stale.empty()) return inventory;  // Ordinary default scan needs no registry access.
#ifdef __linux__
    require(homes.size() <= 8, "Too many Steam profiles");
    std::set<fs::path> defaults;
    for (const auto &home : homes) if (home.is_absolute()) {
      defaults.insert(home/".local/share/Steam");
      defaults.insert(home/".steam/steam");
    }
    for (const auto &base : defaults) {
      const auto registry_file = base/"steamapps/libraryfolders.vdf";
      std::map<std::string,json> registered;
      try {
        if (observe) observe(registry_file);
        registered = steam_registrations(read_catalog_file(registry_file,256 * 1024));
        inventory.registry_read = true;
      } catch (const std::exception &) { continue; }
      for (const auto &[slot,entry] : registered) {
        const fs::path path = field_text(entry,"path");
        if (!safe_steam_folder(path) || defaults.contains(path)) continue;
        const auto content = field_text(entry,"contentid");
        if (content.size() > 32 || content.find_first_not_of("0123456789") != std::string::npos) continue;
        const auto id = digest(json::array({s.profile.generic_string(),p.info.at("digest"),base.generic_string(),
                                           slot,path.generic_string(),content}).dump());
        const auto approved = p.steam_folders.find(id);
        if (!manage && approved == p.steam_folders.end()) continue;
        if (inventory.rows.size() >= 64) continue;
        auto &row = inventory.rows[id];
        row.id = id;
        row.label = path.filename().string() + " (Steam folder " + slot + ")";
        row.path = path;
        row.location = path.generic_string();
        // Only one home can be abbreviated unambiguously on a host with several roots.
        if (!homes.empty() && homes.front().is_absolute()) {
          const auto relative = path.lexically_relative(homes.front());
          if (!relative.empty() && *relative.begin() != "..")
            row.location = relative == "." ? "~" : "~/" + relative.generic_string();
        }
        try {
          if (observe) observe(path);
          auto root = std::make_shared<catalog_fd>();
          root->fd = open_catalog_path(path,true);
          row.root_identity = steam_directory_identity(root->fd);
          row.root = std::move(root);
          row.unavailable = false;
          if (approved != p.steam_folders.end() && approved->second.starts_with(row.root_identity)) {
            row.unavailable = !open_steam_manifests(row,observe);
            if (!row.unavailable && row.binding == approved->second) inventory.stale.erase(id);
            else row.manifests.reset();
          }
        } catch (const std::exception &) { /* Registered but unavailable: never enumerate it. */ }
      }
    }
#endif
    return inventory;
  }

  inline std::string steam_folder_choice(const state &s,const steam_folder &folder,bool approved) {
    return digest(json::array({s.profile.generic_string(),s.revision,folder.id,folder.root_identity,approved}).dump());
  }

  template<class Homes>
  json manage_steam_folders(registry &catalog,const json &body,Homes homes,const source_observer &observe) {
    const auto action = body.at("action").get<std::string>();
    const bool list = action == "steam-folders";
    if (list) only_keys(body,{"action","id"});
    else only_keys(body,{"action","id","folder","choice","revision"});
    require(body.at("id") == "steam", "Choose the installed native Steam source");
    auto policy = catalog.snapshot();
    const auto active = policy->packages.find("steam");
    require(policy->error.empty() && active != policy->packages.end() && active->second.active() &&
            active->second.info.contains("library_folders"), "Connect Steam and grant folder access first");
    const auto &p = active->second;
    if (!list) require(body.at("revision") == policy->revision, "Folder access changed. Refresh Steam folders.");
    auto inventory = checked_steam_folders(*policy,p,homes(),true,observe);
    if (!inventory.stale.empty()) {
      policy->retire_steam_folders(policy->revision,inventory.stale);
      require(list, "Steam registration or volume changed. Review the folders again.");
      policy = catalog.snapshot();
    }
    if (!list) {
      auto found = inventory.rows.find(label(body.at("folder"),64));
      require(found != inventory.rows.end(), "This Steam folder is no longer registered");
      auto &row = found->second;
      const bool approved = p.steam_folders.contains(row.id);
      require(!row.unavailable && body.at("choice") == steam_folder_choice(*policy,row,approved),
              "This Steam folder changed. Review the folders again.");
      if (action == "approve-steam-folder") {
#ifdef __linux__
        require(!approved && open_steam_manifests(row,observe), "The registered Steam folder or its manifests are unavailable");
        catalog.set_steam_folder(policy->revision,row.id,row.binding);
#else
        throw std::invalid_argument("Native Steam folder approvals require Linux");
#endif
      } else {
        require(action == "remove-steam-folder" && approved, "This Steam folder has no access");
        catalog.set_steam_folder(policy->revision,row.id,std::nullopt);
      }
      policy = catalog.snapshot();
    }
    const auto &saved = policy->packages.at("steam").steam_folders;
    auto rows = json::array();
    for (const auto &[id,row] : inventory.rows) {
      const bool approved = saved.contains(id);
      rows.push_back({{"id",id},{"label",row.label},{"location",row.location},{"approved",approved},
                      {"state",row.unavailable ? "unavailable" : approved ? "approved" : "available"},
                      {"choice",row.unavailable ? "" : steam_folder_choice(*policy,row,approved)}});
    }
    std::sort(rows.begin(),rows.end(),[](const auto &a,const auto &b){ return a.at("label") < b.at("label"); });
    return {{"revision",policy->revision},{"registry_state",inventory.registry_read ? "available" : "unavailable"},
            {"folders",std::move(rows)}};
  }
}  // namespace library_catalog
