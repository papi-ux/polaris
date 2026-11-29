// Linux source inputs and the saved single-file Eden launch. No ROM contents
// are read by the catalog. The launcher receives only the player's saved game.
#pragma once

#include "library_catalog_linux_inputs.h"
#ifdef __linux__
#include "emulator_library.h"
#include <charconv>

namespace library_catalog {
  inline bool eden_file_type(const fs::path &path) {
    auto ext = path.extension().string();
    for (auto &c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c-'A'+'a');
    return ext == ".nro" || ext == ".nsp" || ext == ".xci";
  }

  inline bool eden_folder_allowed(const fs::path &folder, const fs::path &home) {
    if (!folder.is_absolute() || folder != folder.lexically_normal() || !linux_source_text(folder.string(),4096)) return false;
    for (const auto &part : folder.relative_path()) if (part.empty() || part.string().starts_with('.')) return false;
    const auto home_in_folder = home.lexically_relative(folder);
    if (!home_in_folder.empty() && *home_in_folder.begin() != "..") return false;
    const auto below = [&](const fs::path &parent, int depth) {
      const auto rel = folder.lexically_relative(parent);
      return !rel.empty() && *rel.begin() != ".." && *rel.begin() != "." && std::distance(rel.begin(),rel.end()) >= depth;
    };
    const auto portal = fs::path("/run/user")/std::to_string(::getuid())/"doc";
    if (below(portal,2)) {
      const auto rel = folder.lexically_relative(portal);
      const auto id = rel.begin()->string();
      return id.size() <= 64 && std::all_of(id.begin(),id.end(),[](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      });
    }
    return below(home,1) || below("/mnt",2) || below("/media",2) || below("/run/media",3);
  }

  inline std::map<unsigned,fs::path> eden_configured_folders(const std::string &ini,const fs::path &home) {
    static constexpr std::string_view prefix = "Paths\\gamedirs\\";
    std::map<unsigned,fs::path> entries;
    std::optional<unsigned> size;
    bool ui = false;
    auto number = [](std::string_view value) -> std::optional<unsigned> {
      unsigned n = 0;
      const auto last = value.data()+value.size();
      const auto result = std::from_chars(value.data(),last,n);
      if (result.ec != std::errc{} || result.ptr != last || n>128) return {};
      return n;
    };
    std::istringstream input(ini);
    for (std::string line; std::getline(input,line);) {
      if (!line.empty() && line.back()=='\r') line.pop_back();
      if (line.starts_with('[')) { ui = line=="[UI]"; continue; }
      const auto sep=line.find('=');
      if (!ui || sep==std::string::npos) continue;
      auto key=std::string_view(line).substr(0,sep);
      auto value=std::string_view(line).substr(sep+1);
      while (!key.empty() && key.back()==' ') key.remove_suffix(1);
      while (!value.empty() && value.front()==' ') value.remove_prefix(1);
      if (!key.starts_with(prefix)) continue;
      key.remove_prefix(prefix.size());
      if (key=="size") {
        require(!size && (size=number(value)).has_value(),"Eden has an unsupported game-folder list.");
      } else if (key.ends_with("\\path")) {
        const auto n=number(key.substr(0,key.size()-5));
        if (!n || *n==0) continue;
        if (value.size()>=2 && value.front()=='"' && value.back()=='"') { value.remove_prefix(1); value.remove_suffix(1); }
        require(entries.emplace(*n,fs::path(value)).second,"Eden's game-folder list is ambiguous.");
      }
    }
    std::map<unsigned,fs::path> result;
    std::set<fs::path> seen;
    for (const auto &[index,folder] : entries) {
      if (index <= size.value_or(0) && eden_folder_allowed(folder,home) &&
          seen.insert(folder).second) result.emplace(index,folder);
    }
    return result;
  }

  inline std::string eden_target(const fs::path &path,const std::string &install) {
    return digest(json::array({"eden-file-v1", install, path.string()}).dump());
  }
  inline std::string eden_command(const std::string &target) {
    return "polaris --catalog-eden " + target;
  }
  // Resolve the running host before the game enters a mount or PID namespace.
  // Only the host executable and the opaque target travel in the command.
  inline std::string eden_host_command(const std::string &target, bool local_game = false) {
    const fs::path running_host = "/proc/self/exe";
    std::error_code error;
    const auto path = fs::canonical(running_host, error);
    require(valid_digest(target) && !error && path.is_absolute() &&
            fs::equivalent(path, running_host, error) && !error && ::access(path.c_str(), X_OK) == 0,
            "The running Polaris executable is no longer installed at its original location.");
    return emulator_library::shell_quote(path.string()) + (local_game ? " --catalog-local-game " : " --catalog-eden ") + target;
  }

  inline json eden_binding(const fs::path &path,const std::string &install,const struct stat &st) {
    return {{"file",path.string()},{"installation",install},{"device",st.st_dev},{"inode",st.st_ino},
            {"size",st.st_size},{"changed_seconds",st.st_ctim.tv_sec},{"changed_nanoseconds",st.st_ctim.tv_nsec}};
  }

  template<class Observe,class Add>
  void discover_eden_files(const std::string &ini,const fs::path &home,const std::string &install,
                           Observe observe,Add add,std::string &status,unsigned &remaining,json &warnings) {
    const auto folders = eden_configured_folders(ini,home);
    bool read_folder = false, missing = false, denied = false, unavailable = false;
    for (const auto &[folder_number,dir] : folders) {
      observe(dir);
      int opened = -1;
      try { opened = open_catalog_path(dir,true); }
      catch (const std::system_error &e) {
        if (e.code()==std::errc::permission_denied) denied = true;
        else if (e.code()==std::errc::no_such_file_or_directory || e.code()==std::errc::not_a_directory) missing = true;
        else unavailable = true;
        continue;
      }
      catalog_fd directory {opened};
      read_folder = true;
      for (const auto &name : catalog_directory_names_at(directory.fd,remaining)) {
        --remaining;
        const auto path=dir/name;
        if (name.starts_with('.') || !eden_file_type(path) || !linux_source_text(name,256) || path.stem().empty()) continue;
        struct stat st {};
        if (::fstatat(directory.fd,name.c_str(),&st,AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
        const auto target=eden_target(path,install);
        const auto private_choice=eden_binding(path,install,st);
        add(json{{"source","eden"},{"install",install},{"name",path.stem().string()},{"identity",target},
                 {"folder_number",folder_number},{"file_type",path.extension().string().substr(1)},
                 {"file_revision",digest(json::array({st.st_dev,st.st_ino,st.st_size,st.st_ctim.tv_sec,st.st_ctim.tv_nsec}).dump())}},
            private_choice);
      }
    }
    if ((missing || denied || unavailable) && warnings.size() < 8)
      warnings.push_back("Some configured Eden folders could not be opened. Check the folder or reconnect its drive.");
    if (read_folder || folders.empty()) status = "available";
    else if (status != "available") status = denied ? "denied" : unavailable ? "unavailable" : "missing";
  }

  // Re-resolve the saved file without consulting Eden configuration, catalog
  // grants or packages. A replaced or redirected game needs a new review.
  inline std::vector<std::string> eden_saved_arguments(const json &binding,const std::string &target) {
    const fs::path file=binding.at("file").get<std::string>();
    const auto install=binding.at("installation").get<std::string>();
    require((install=="native" || install=="flatpak") && file.is_absolute() && file==file.lexically_normal() &&
            eden_file_type(file) && valid_digest(target) && target==eden_target(file,install),"Saved Eden game is unavailable.");
    catalog_fd directory {open_catalog_path(file.parent_path(),true)};
    struct stat st {};
    require(!::fstatat(directory.fd,file.filename().c_str(),&st,AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode) &&
            binding==eden_binding(file,install,st),"Saved Eden game changed. Review it again.");
    if (install=="native") return {"eden","-f","-g",file.string()};
    return {"flatpak","run","--file-forwarding","dev.eden_emu.eden","-f","-g","@@",file.string(),"@@"};
  }

  inline int run_saved_eden(const char *target) {
    try {
      const char *value=std::getenv("POLARIS_SAVED_EDEN_FILE");
      if (!value || std::string_view(value).size()>16384) return 2;
      auto binding=json::parse(value);
      ::unsetenv("POLARIS_SAVED_EDEN_FILE");
      auto args=eden_saved_arguments(binding,target);
      std::vector<char *> argv;
      for (auto &arg : args) argv.push_back(arg.data());
      argv.push_back(nullptr);
      ::execvp(argv.front(),argv.data());
    } catch (const std::exception &) {}
    return 2;
  }
} // namespace library_catalog
#endif
