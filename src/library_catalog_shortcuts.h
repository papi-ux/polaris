// A menu ID selects its highest-priority XDG entry. GIO owns desktop-entry
// parsing, visibility and activation. Neither the catalog nor a game name
// contributes command text to a shell.
#pragma once
#include "library_catalog_rom_folders.h"
#if defined(__linux__) && defined(POLARIS_BUILD_GIO)
#include <gio/gdesktopappinfo.h>

namespace library_catalog::local_games {
  using app_info = std::unique_ptr<GDesktopAppInfo,decltype(&g_object_unref)>;
  using key_file = std::unique_ptr<GKeyFile,decltype(&g_key_file_unref)>;

  inline bool menu_id(const std::string &id) {
    return id.size() > 8 && id.size() <= 192 && id.ends_with(".desktop") && std::isalnum(static_cast<unsigned char>(id[0])) &&
      std::all_of(id.begin(),id.end(),[](unsigned char c){return (c>='a' && c<='z') || (c>='A' && c<='Z') ||
              (c>='0' && c<='9') || c=='_' || c=='-' || c=='.';});
  }

  inline bool beneath(const fs::path &file,const fs::path &root) {
    const auto rel = file.lexically_relative(root);
    return !rel.empty() && *rel.begin()!=".." && *rel.begin()!=".";
  }

  inline std::vector<fs::path> menu_roots(const fs::path &home) {
    std::vector<fs::path> roots;
    const auto add = [&](fs::path path) {
      if (path.is_absolute() && path==path.lexically_normal() && roots.size()<32 &&
          std::find(roots.begin(),roots.end(),path)==roots.end()) roots.push_back(std::move(path));
    };
    const bool session_home = std::getenv("HOME") && home==std::getenv("HOME");
    const char *user = session_home ? std::getenv("XDG_DATA_HOME") : nullptr;
    add((user && fs::path(user).is_absolute() ? fs::path(user) : home/".local/share")/"applications");
    const char *data = session_home ? std::getenv("XDG_DATA_DIRS") : nullptr;
    std::istringstream dirs(data && *data ? data : "/usr/local/share:/usr/share");
    for (std::string dir; std::getline(dirs,dir,':');) if (!dir.empty()) add(fs::path(dir)/"applications");
    for (const auto &root : flatpak_roots(home)) add(root/"exports/share/applications");
    return roots;
  }

  // The same ID can have both dashed and nested forms. A collision within
  // one priority layer has no defined winner under the desktop-entry spec.
  inline void find_menu_file(const fs::path &dir,std::string_view rest,std::vector<fs::path> &matches,unsigned depth=0) {
    if (depth>5 || matches.size()>1) return;
    const auto direct = dir/rest;
    struct stat st {};
    if (!::lstat(direct.c_str(),&st)) matches.push_back(direct);
    else if (errno!=ENOENT && errno!=ENOTDIR) throw std::system_error(errno,std::generic_category(),"Application-menu entry");
    for (auto dash=rest.find('-'); dash!=rest.npos; dash=rest.find('-',dash+1)) {
      const auto child=dir/rest.substr(0,dash);
      if (dash && !::lstat(child.c_str(),&st) && S_ISDIR(st.st_mode))
        find_menu_file(child,rest.substr(dash+1),matches,depth+1);
    }
  }

  inline fs::path effective_entry(const fs::path &home,const std::string &id) {
    require(menu_id(id),"Invalid application-menu ID.");
    for (const auto &dir : menu_roots(home)) {
      std::vector<fs::path> matches;
      find_menu_file(dir,id,matches);
      if (matches.empty()) continue;
      if (matches.size()!=1) return {};
      std::error_code ec;
      const auto real=fs::canonical(matches.front(),ec);
      if (ec) return {};
      if (beneath(real,dir)) return matches.front();
      // Flatpak exports are normally symlinks into an installed deployment.
      for (const auto &root : flatpak_roots(home))
        if (dir==root/"exports/share/applications" && beneath(real,root/"app")) return matches.front();
      return {};
    }
    return {};
  }

  inline std::string shortcut_target(const std::string &id) {
    return digest(json::array({"desktop-game-v1",id}).dump());
  }

  inline bool launcher_word(std::string word) {
    std::transform(word.begin(),word.end(),word.begin(),[](unsigned char c){return char(std::tolower(c));});
    static const std::set<std::string> reserved {"steam","lutris","heroic","legendary","retroarch","eden","polaris","sunshine",
      "com.valvesoftware.steam","net.lutris.lutris","com.heroicgameslauncher.hgl","org.libretro.retroarch","dev.eden_emu.eden",
      "org.dolphinemu.dolphin-emu","org.duckstation.duckstation","net.pcsx2.pcsx2","org.ppsspp.ppsspp","io.mgba.mgba","info.cemu.cemu",
      "dolphin-emu","duckstation-qt","pcsx2-qt","ppssppsdl","ppssppqt","mgba-qt","cemu","org.prismlauncher.prismlauncher"};
    if (word.ends_with(".desktop")) word.resize(word.size()-8);
    return reserved.contains(word) || word.starts_with("steam-") || word.starts_with("lutris-") ||
           word.starts_with("heroic-") || word.starts_with("steam://") || word.starts_with("lutris:") || word.starts_with("heroic:");
  }

  inline std::vector<std::string> command_words(const char *command) {
    gint argc=0;
    gchar **argv=nullptr;
    if (!command || !g_shell_parse_argv(command,&argc,&argv,nullptr)) return {};
    std::vector<std::string> words(argv,argv+argc);
    g_strfreev(argv);
    return words;
  }

  inline fs::path menu_executable(const std::string &name) {
    const fs::path path(name);
    if (!path.is_absolute() && path.has_parent_path()) return {};
    const auto resolved=path.is_absolute() ? path : installed_binary(name);
    struct stat st {};
    if (resolved.empty() || ::stat(resolved.c_str(),&st) || !S_ISREG(st.st_mode) || ::access(resolved.c_str(),X_OK)) return {};
    std::error_code ec;
    return fs::canonical(resolved,ec);
  }

  // GIO can start native menu entries using env NAME=value executable. Only
  // recognize that ordinary form when comparing routes and checking installation.
  inline bool environment_assignment(const std::string &word) {
    const auto end=word.find('=');
    if (!end || end==std::string::npos || !(std::isalpha(static_cast<unsigned char>(word[0])) || word[0]=='_')) return false;
    return std::all_of(word.begin()+1,word.begin()+end,[](unsigned char c){ return std::isalnum(c) || c=='_'; });
  }

  inline std::string command_identity(std::vector<std::string> words) {
    std::erase_if(words,[](const auto &word){ return word=="%f" || word=="%F" || word=="%u" || word=="%U"; });
    if (words.empty()) return {};
    const auto path=menu_executable(words.front());
    if (path.empty()) return {};
    words.front()=path.string();
    return digest(json(words).dump());
  }

  struct menu_entry {
    candidate record;
    app_info app {nullptr,g_object_unref};
  };

  inline std::optional<menu_entry> read_menu_entry(const fs::path &home,const std::string &id) {
    if (!menu_id(id) || launcher_word(id)) return {};
    const auto file = effective_entry(home,id);
    if (file.empty()) return {};
    std::error_code ec;
    const auto real = fs::canonical(file,ec);
    if (ec) return {};
    const auto raw = read_catalog_file(real,128*1024);
    key_file keys(g_key_file_new(),g_key_file_unref);
    if (!g_key_file_load_from_data(keys.get(),raw.data(),raw.size(),G_KEY_FILE_KEEP_TRANSLATIONS,nullptr)) return {};
    app_info info(g_desktop_app_info_new_from_keyfile(keys.get()),g_object_unref);
    if (!info || g_desktop_app_info_get_is_hidden(info.get()) || !g_app_info_should_show(G_APP_INFO(info.get()))) return {};
    const char *cats=g_desktop_app_info_get_categories(info.get());
    if (!cats || (";"+std::string(cats)+";").find(";Game;")==std::string::npos) return {};
    auto words = command_words(g_app_info_get_commandline(G_APP_INFO(info.get())));
    // A launchable, installed executable is required. Dedicated launcher entries
    // and their generated per-game shortcuts belong to their original source.
    auto indirect=[](const std::string &arg) {
      const auto base=fs::path(arg).filename().string();
      static const std::set<std::string> shells {"sh","bash","dash","zsh","fish","csh","tcsh","ksh"};
      return launcher_word(arg) || launcher_word(base) || shells.contains(base) ||
             (arg.starts_with("--command=") && shells.contains(arg.substr(10)));
    };
    if (words.empty() || std::any_of(words.begin(),words.end(),indirect)) return {};
    const auto program=fs::path(words.front());
    if (menu_executable(words.front()).empty()) return {};
    gchar *field=g_desktop_app_info_get_string(info.get(),"X-Flatpak");
    const std::string flat=field ? field : "";
    g_free(field);
    if (!flat.empty()) {
      if (!contract::desktop_id(flat+".desktop") || !flatpak_installed(home,flat) || launcher_word(flat) ||
          program.filename()!="flatpak" || words.size()<3 || words[1]!="run") return {};
      // A Flatpak export names its application after the run options. It must
      // actually select the deployed application declared by X-Flatpak.
      const auto app=std::find_if(words.begin()+2,words.end(),[](const auto &word){ return !word.starts_with('-'); });
      if (app==words.end() || *app!=flat) return {};
    } else if (program.filename()=="flatpak") return {};
    else if (program.filename()=="env") {
      const auto executable=std::find_if_not(words.begin()+1,words.end(),environment_assignment);
      if (executable==words.end() || executable->starts_with('-') || fs::path(*executable).filename()=="flatpak" ||
          menu_executable(*executable).empty()) return {};
    }
    const auto *localized=g_app_info_get_name(G_APP_INFO(info.get()));
    if (!localized || !linux_source_text(localized,240)) return {};
    const std::string install=flat.empty() ? "native" : "flatpak";
    const json binding {{"source","linux-game-shortcuts"},{"desktop_id",id},{"installation",install},
                        {"path",file.string()},{"digest",digest(raw)},
                        {"route_digest",g_desktop_app_info_get_boolean(info.get(),"DBusActivatable") ? shortcut_target(id) : command_identity(words)}};
    candidate record {shortcut_target(id),localized,install,{{"source","linux-game-shortcuts"},{"desktop_id",id}},binding};
    // Keep OS activation semantics, including a D-Bus-activatable entry's ID.
    // Re-read after GIO parses the file so a replacement invalidates this review.
    app_info activation(g_desktop_app_info_new_from_filename(file.c_str()),g_object_unref);
    if (!activation || real!=fs::canonical(file,ec) || ec || read_catalog_file(real,128*1024)!=raw) return {};
    return menu_entry {std::move(record),std::move(activation)};
  }

  inline void collect_menu_ids(int dir,std::string prefix,std::set<std::string> &ids,size_t &budget,unsigned depth=0) {
    const auto names=catalog_directory_names_at(dir,budget);
    budget-=names.size();
    for (const auto &name : names) {
      if (name.starts_with('.')) continue;
      const auto id=prefix+name;
      if (menu_id(id)) { ids.insert(id); continue; }
      if (depth>=5 || id.size()>160) continue;
      catalog_fd child {::openat(dir,name.c_str(),O_RDONLY|O_NOFOLLOW|O_DIRECTORY|O_CLOEXEC)};
      if (child.fd>=0) collect_menu_ids(child.fd,id+"-",ids,budget,depth+1);
    }
  }

  inline bool saved_shortcut(const json &app,const menu_entry &entry) {
    const auto id=field_text(entry.record.binding,"desktop_id");
    if (field_text(app.value("catalog-launch",json::object()),"target")==id) return true;
    const auto route=field_text(entry.record.binding,"route_digest");
    if (!route.empty() && field_text(app.value("catalog-local-game",json::object()),"route_digest")==route) return true;
    auto matches=[&](const std::string &command) {
      auto words=command_words(command.c_str());
      if (words.empty()) return false;
      if (fs::path(words.front()).filename()=="setsid") words.erase(words.begin());
      if (words.empty()) return false;
      const auto binary=fs::path(words.front()).filename();
      if ((binary=="gtk-launch" && words.size()==2 && (words[1]==id || words[1]+".desktop"==id)) ||
          (binary=="gio" && words.size()==3 && words[1]=="launch" && words[2]==field_text(entry.record.binding,"path"))) return true;
      return !route.empty() && command_identity(std::move(words))==route;
    };
    if (matches(field_text(app,"cmd"))) return true;
    const auto entries=app.find("detached");
    return entries!=app.end() && entries->is_array() && std::any_of(entries->begin(),entries->end(),[&](const auto &s){
      return s.is_string() && matches(s.template get<std::string>());});
  }

  inline std::vector<candidate> menu_games(const fs::path &home,const json &saved,const std::string &owner,json &warnings,std::string &state) {
    std::set<std::string> ids;
    size_t budget=8192;
    bool accessible=false;
    for (const auto &root : menu_roots(home)) {
      try {
        catalog_fd directory {open_catalog_path(root,true)};
        collect_menu_ids(directory.fd,"",ids,budget);
        accessible=true;
      } catch (const std::system_error &e) {
        if (e.code()!=std::errc::no_such_file_or_directory && e.code()!=std::errc::not_a_directory)
          warnings.push_back("An application-menu directory could not be read.");
      }
    }
    state=accessible ? "available" : "missing";
    std::vector<candidate> rows;
    std::set<std::string> offered_routes;
    for (const auto &id : ids) {
      try {
        auto entry=read_menu_entry(home,id);
        if (!entry) continue;
        const auto record=owner+":"+entry->record.target;
        if (std::any_of(saved.begin(),saved.end(),[&](const auto &row){
              return !(field_text(row,"catalog-source-id")==owner && field_text(row,"catalog-record-id")==record) && saved_shortcut(row,*entry);
            })) continue;
        if (offered_routes.insert(field_text(entry->record.binding,"route_digest")).second)
          rows.push_back(std::move(entry->record));
      } catch (const std::exception &) {
        // One removed or unreadable file cannot hide other valid menu entries.
        if (warnings.empty()) warnings.push_back("Some application-menu entries could not be read.");
      }
    }
    return rows;
  }
} // namespace library_catalog::local_games
#endif
