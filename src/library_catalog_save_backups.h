/**
 * @file src/library_catalog_save_backups.h
 * @brief Game Save Backups: one saved game's saves, backed up and restored with the host's own Ludusavi.
 *
 * Polaris never installs Ludusavi and never runs a command a package supplies. It runs the `ludusavi`
 * found on the host's PATH with a fixed argument list for exactly one confirmed Ludusavi title and the
 * one folder the player chose, under a private configuration directory that Polaris writes before
 * each run: cloud sync and release checks off, roots only for the selected game's store, and no
 * implicit manifest update. Ludusavi reads an empty game list from stdin and then backs up every game,
 * so the title is always passed after `--` and stdin is /dev/null. See
 * kit SAVE-BACKUPS-CONTRACT-11.0.0.md and docs/game-save-backups.md.
 */
#pragma once

#ifdef __linux__

  #include "library_catalog.h"
  #include "platform/linux/executable_path.h"
  #include "posix_child_reaper.h"

  #include <array>
  #include <cctype>
  #include <cerrno>
  #include <chrono>
  #include <ctime>
  #include <fcntl.h>
  #include <fstream>
  #include <iterator>
  #include <mutex>
  #include <poll.h>
  #include <signal.h>
  #include <spawn.h>
  #include <sys/stat.h>
  #include <sys/wait.h>
  #include <thread>
  #include <unistd.h>

namespace library_catalog::save_backups {
  inline constexpr const char *package_id = "game-save-backups";
  inline constexpr const char *tool_kind = "ludusavi-save-backups";
  inline constexpr int default_keep = 5;
  inline constexpr size_t file_list_limit = 500;
  inline constexpr const char *flatpak_id = "com.github.mtkennerly.ludusavi";

  struct paths_t {
    fs::path home;  ///< the account Polaris runs as
    fs::path appdata;  ///< Polaris's own configuration directory
    fs::path private_dir() const { return appdata / "game-save-backups" / "ludusavi"; }
  };

  // ---------------------------------------------------------------------------------------------
  // Values a player supplies

  inline bool plain_text(std::string_view text, size_t limit) {
    return !text.empty() && text.size() <= limit &&
      std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; });
  }

  // An exact Ludusavi title. It is passed after `--`, so a leading dash is only text.
  inline std::string valid_title(const json &value) {
    require(value.is_string() && plain_text(value.get_ref<const std::string &>(), 256), "Choose a Ludusavi title.");
    return value.get<std::string>();
  }

  // A backup name as Ludusavi lists it, such as backup-20261123T105127Z. It must also be in the current list.
  inline std::string valid_backup_name(const json &value) {
    require(value.is_string(), "Choose a backup.");
    const auto &name = value.get_ref<const std::string &>();
    require(!name.empty() && name.size() <= 64 && name.front() != '-' &&
              std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '_' || c == '-'; }),
            "Choose a backup from the list.");
    return name;
  }

  inline bool inside(const fs::path &child, const fs::path &parent) {
    auto c = child.begin(), p = parent.begin();
    for (; p != parent.end(); ++p, ++c)
      if (c == child.end() || *c != *p) return false;
    return c != child.end();
  }

  /**
   * The folder backups go to, as an absolute normalized path. It must be inside the player's home or a
   * removable-media mount, never Polaris's own configuration, and every existing part of it must resolve
   * inside those places. Ludusavi creates the missing part on the first backup.
   */
  inline std::string normalize_destination(const json &value, const paths_t &paths) {
    require(value.is_string(), "Enter a folder for the backups.");
    auto text = value.get<std::string>();
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.erase(text.begin());
    require(plain_text(text, 1024), "Enter a folder for the backups.");
    fs::path path = text;
    if (text == "~" || text.starts_with("~/")) path = paths.home / text.substr(std::min<size_t>(2, text.size()));
    require(path.is_absolute(), "Enter a full folder path, such as ~/Game Save Backups.");
    for (const auto &part : path)
      require(part != "..", "Enter the folder without '..'.");
    path = path.lexically_normal();
    if (path.has_filename() == false) path = path.parent_path();
    const auto home = paths.home.lexically_normal();
    const std::array<fs::path, 3> media {fs::path("/run/media"), fs::path("/media"), fs::path("/mnt")};
    const auto allowed = [&](const fs::path &candidate) {
      return inside(candidate, home) || std::any_of(media.begin(), media.end(), [&](const auto &m) { return inside(candidate, m); });
    };
    require(allowed(path), "Choose a folder inside your home folder or on a mounted drive.");
    const auto appdata = paths.appdata.lexically_normal();
    require(path != appdata && !inside(path, appdata) && !inside(appdata, path),
            "Choose a folder outside Polaris's own settings.");
    // The deepest existing part decides where the folder really is.
    fs::path existing = path;
    std::error_code ec;
    while (!fs::exists(fs::symlink_status(existing, ec)) && existing.has_parent_path() && existing != existing.parent_path())
      existing = existing.parent_path();
    const auto real = fs::canonical(existing, ec);
    require(!ec && fs::is_directory(real, ec), "That folder isn't a directory this host can use.");
    const auto real_home = fs::canonical(home, ec);
    require(!ec, "Polaris can't read your home folder.");
    const bool real_allowed = real == real_home || inside(real, real_home) ||
      std::any_of(media.begin(), media.end(), [&](const auto &m) { return inside(real, m); });
    const auto real_appdata = fs::weakly_canonical(appdata, ec);
    require(real_allowed && (ec || (real != real_appdata && !inside(real, real_appdata))),
            "That folder leads outside your home folder or mounted drives.");
    require(::access(real.c_str(), W_OK | X_OK) == 0, "Polaris can't write to that folder.");
    return path.string();
  }

  inline int valid_keep(const json &value) {
    require(value.is_number_integer() && value.get<int>() >= 1 && value.get<int>() <= 20, "Keep between 1 and 20 backups.");
    return value.get<int>();
  }

  // ---------------------------------------------------------------------------------------------
  // The saved game, as the Library has it

  struct game_t {
    std::string uuid, name, source, steam_appid, lutris_slug, gog_id;
  };

  inline game_t game_from_row(const json &row) {
    game_t game {field_text(row, "uuid"), field_text(row, "name"), field_text(row, "source")};
    const auto digits = [](const std::string &text) {
      return !text.empty() && text.size() <= 12 && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c); });
    };
    if (const auto id = field_text(row, "steam-appid"); digits(id)) game.steam_appid = id;
    if (const auto slug = field_text(row, "lutris-slug"); plain_text(slug, 128) && slug.front() != '-') game.lutris_slug = slug;
    if (field_text(row, "heroic-store") == "gog")
      if (const auto id = field_text(row, "heroic-app-name"); digits(id)) game.gog_id = id;
    return game;
  }

  // ---------------------------------------------------------------------------------------------
  // The host's Ludusavi

  struct ludusavi_t {
    std::string exe;  ///< absolute path of the native command, or empty
    bool flatpak = false;  ///< only the Flatpak was found; Polaris does not drive it
  };

  inline ludusavi_t locate(const paths_t &paths, const char *path_override = nullptr) {
    ludusavi_t found;
    const auto candidate = platf::linux_util::find_executable_in_path("ludusavi", path_override);
    std::error_code ec;
    if (!candidate.empty() && candidate.front() == '/') {
      const auto real = fs::canonical(candidate, ec);
      if (!ec && platf::linux_util::is_executable_file(real.string())) found.exe = real.string();
    }
    for (const auto &dir : {paths.home / ".local/share/flatpak/app" / flatpak_id, fs::path("/var/lib/flatpak/app") / flatpak_id})
      if (fs::is_directory(dir, ec)) found.flatpak = true;
    return found;
  }

  // ---------------------------------------------------------------------------------------------
  // Private configuration and argument lists

  inline std::string yaml_string(const std::string &text) {
    // JSON string syntax is valid YAML for a double-quoted scalar.
    return json(text).dump();
  }

  // Roots only for the selected game's own store, and only where they exist.
  inline json roots_for(const game_t &game, const fs::path &home) {
    json roots = json::array();
    std::error_code ec;
    const auto add = [&](const char *store, const fs::path &path) {
      if (fs::is_directory(path, ec)) roots.push_back({{"store", store}, {"path", path.string()}});
    };
    if (!game.steam_appid.empty() || game.source == "steam") {
      add("steam", home / ".steam/steam");
      add("steam", home / ".var/app/com.valvesoftware.Steam/.steam/steam");
    }
    if (game.source.starts_with("heroic") || !game.gog_id.empty()) {
      add("heroic", home / ".config/heroic");
      add("heroic", home / ".var/app/com.heroicgameslauncher.hgl/config/heroic");
    }
    if (game.source == "lutris" || !game.lutris_slug.empty()) {
      add("lutris", home / ".config/lutris");
      add("lutris", home / ".var/app/net.lutris.Lutris/config/lutris");
    }
    return roots;
  }

  inline std::string config_yaml(const std::string &destination, int keep, const json &roots) {
    std::string out = "---\n";
    out += "manifest:\n  enable: true\n";
    out += "release:\n  check: false\n";
    out += "cloud:\n  remote: ~\n  path: ludusavi-backup\n  synchronize: false\n";
    out += "apps:\n  rclone:\n    path: \"\"\n    arguments: \"\"\n";
    out += "customGames: []\n";
    out += "redirects: []\n";
    out += "roots:";
    if (roots.empty()) out += " []\n";
    else {
      out += "\n";
      for (const auto &root : roots)
        out += "  - store: " + root.at("store").get<std::string>() + "\n    path: " + yaml_string(root.at("path").get<std::string>()) + "\n";
    }
    const auto dest = destination.empty() ? std::string("~") : destination;
    out += "backup:\n  path: " + yaml_string(dest) + "\n  format:\n    chosen: simple\n  retention:\n    full: " + std::to_string(keep) +
           "\n    differential: 0\n  onlyConstructive: false\n";
    out += "restore:\n  path: " + yaml_string(dest) + "\n  reverseRedirects: false\n";
    return out;
  }

  inline std::vector<std::string> base_argv(const ludusavi_t &ludusavi, const paths_t &paths) {
    return {ludusavi.exe, "--config", paths.private_dir().string(), "--no-manifest-update"};
  }

  inline std::vector<std::string> find_argv(const ludusavi_t &l, const paths_t &p, const game_t &game) {
    auto argv = base_argv(l, p);
    for (const char *arg : {"find", "--api", "--multiple", "--normalized"}) argv.emplace_back(arg);
    if (!game.steam_appid.empty()) argv.insert(argv.end(), {"--steam-id", game.steam_appid});
    if (!game.gog_id.empty()) argv.insert(argv.end(), {"--gog-id", game.gog_id});
    if (!game.lutris_slug.empty()) argv.insert(argv.end(), {"--lutris-id", game.lutris_slug});
    argv.insert(argv.end(), {"--", game.name});
    return argv;
  }

  inline std::vector<std::string> title_argv(const ludusavi_t &l, const paths_t &p, const std::string &title) {
    auto argv = base_argv(l, p);
    argv.insert(argv.end(), {"find", "--api", "--", title});
    return argv;
  }

  inline std::vector<std::string> backup_argv(const ludusavi_t &l, const paths_t &p, const std::string &destination,
                                              const std::string &title, bool preview, int keep) {
    auto argv = base_argv(l, p);
    argv.insert(argv.end(), {"backup", "--api", preview ? "--preview" : "--force", "--no-cloud-sync", "--path", destination});
    if (!preview) argv.insert(argv.end(), {"--format", "simple", "--full-limit", std::to_string(keep), "--differential-limit", "0"});
    argv.insert(argv.end(), {"--", title});
    return argv;
  }

  inline std::vector<std::string> list_argv(const ludusavi_t &l, const paths_t &p, const std::string &destination, const std::string &title) {
    auto argv = base_argv(l, p);
    argv.insert(argv.end(), {"backups", "--api", "--path", destination, "--", title});
    return argv;
  }

  inline std::vector<std::string> restore_argv(const ludusavi_t &l, const paths_t &p, const std::string &destination,
                                               const std::string &title, const std::string &backup, bool preview) {
    auto argv = base_argv(l, p);
    argv.insert(argv.end(), {"restore", "--api", preview ? "--preview" : "--force", "--no-cloud-sync", "--path", destination,
                             "--backup", backup, "--", title});
    return argv;
  }

  inline std::vector<std::string> manifest_update_argv(const ludusavi_t &l, const paths_t &p) {
    return {l.exe, "--config", p.private_dir().string(), "manifest", "update"};
  }

  // Only what Ludusavi needs to resolve home-relative save paths. No display, so no dialog can open.
  inline std::vector<std::string> child_environment(const paths_t &paths, const std::function<const char *(const char *)> &get = std::getenv) {
    std::vector<std::string> env {"HOME=" + paths.home.string(), "PATH=/usr/local/bin:/usr/bin:/bin", "LANG=C.UTF-8"};
    for (const char *key : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "USER", "LOGNAME"}) {
      const char *value = get(key);
      if (value && *value && plain_text(value, 4096)) env.push_back(std::string(key) + "=" + value);
    }
    return env;
  }

  // ---------------------------------------------------------------------------------------------
  // Running Ludusavi

  struct run_result {
    int exit = -1;
    std::string out, err;
    bool started = false, timed_out = false, cancelled = false, overflow = false;
  };

  using cancel_check = std::function<bool()>;

  inline run_result run(const std::vector<std::string> &argv, const std::vector<std::string> &env, const fs::path &cwd,
                        std::chrono::milliseconds timeout, const cancel_check &cancelled = {},
                        size_t out_limit = 32u << 20, size_t err_limit = 64u << 10) {
    run_result result;
    require(!argv.empty() && !argv.front().empty() && argv.front().front() == '/', "Ludusavi is not available.");
    int out_pipe[2], err_pipe[2];
    if (::pipe2(out_pipe, O_CLOEXEC) != 0) return result;
    if (::pipe2(err_pipe, O_CLOEXEC) != 0) {
      ::close(out_pipe[0]);
      ::close(out_pipe[1]);
      return result;
    }
    struct fds_t {
      std::array<int, 4> fd;
      ~fds_t() { for (int f : fd) if (f >= 0) ::close(f); }
    } fds {{out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}};
    for (int f : {fds.fd[0], fds.fd[2]}) ::fcntl(f, F_SETFL, O_NONBLOCK);
    struct actions_t {
      posix_spawn_file_actions_t value;
      bool ready = posix_spawn_file_actions_init(&value) == 0;
      ~actions_t() { if (ready) posix_spawn_file_actions_destroy(&value); }
    } actions;
    struct attributes_t {
      posix_spawnattr_t value;
      bool ready = posix_spawnattr_init(&value) == 0;
      ~attributes_t() { if (ready) posix_spawnattr_destroy(&value); }
    } attributes;
    if (!actions.ready || !attributes.ready) return result;
    sigset_t mask, defaults;
    sigemptyset(&mask);
    sigemptyset(&defaults);
    for (int s : {SIGTERM, SIGINT, SIGPIPE, SIGHUP}) sigaddset(&defaults, s);
    const short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (posix_spawnattr_setflags(&attributes.value, flags) != 0 || posix_spawnattr_setpgroup(&attributes.value, 0) != 0 ||
        posix_spawnattr_setsigmask(&attributes.value, &mask) != 0 || posix_spawnattr_setsigdefault(&attributes.value, &defaults) != 0 ||
        posix_spawn_file_actions_addchdir_np(&actions.value, cwd.c_str()) != 0 ||
        posix_spawn_file_actions_addopen(&actions.value, STDIN_FILENO, "/dev/null", O_RDONLY, 0) != 0 ||
        posix_spawn_file_actions_adddup2(&actions.value, fds.fd[1], STDOUT_FILENO) != 0 ||
        posix_spawn_file_actions_adddup2(&actions.value, fds.fd[3], STDERR_FILENO) != 0 ||
        posix_spawn_file_actions_addclosefrom_np(&actions.value, STDERR_FILENO + 1) != 0)
      return result;
    std::vector<char *> args, envp;
    for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    for (const auto &e : env) envp.push_back(const_cast<char *>(e.c_str()));
    envp.push_back(nullptr);
    pid_t child = -1;
    util::posix_children::protected_child_t ownership;
    if (posix_spawn(&child, argv.front().c_str(), &actions.value, &attributes.value, args.data(), envp.data()) != 0) return result;
    ownership.publish(child);
    result.started = true;
    ::close(fds.fd[1]);
    ::close(fds.fd[3]);
    fds.fd[1] = fds.fd[3] = -1;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool out_open = true, err_open = true;
    std::array<char, 16384> buffer;
    const auto drain = [&](int fd, std::string &into, size_t limit, bool &open) {
      for (;;) {
        const auto n = ::read(fd, buffer.data(), buffer.size());
        if (n > 0) {
          if (into.size() + static_cast<size_t>(n) > limit) {
            result.overflow = true;
            return;
          }
          into.append(buffer.data(), static_cast<size_t>(n));
        } else if (n == 0) {
          open = false;
          return;
        } else {
          if (errno == EINTR) continue;
          if (errno != EAGAIN && errno != EWOULDBLOCK) open = false;
          return;
        }
      }
    };
    for (;;) {
      if (out_open) drain(fds.fd[0], result.out, out_limit, out_open);
      if (err_open) drain(fds.fd[2], result.err, err_limit, err_open);
      if (result.overflow) break;
      siginfo_t info {};
      if (::waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT) < 0 && errno != EINTR) break;
      if (info.si_pid == child && !out_open && !err_open) break;
      if (cancelled && cancelled()) {
        result.cancelled = true;
        break;
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
      if (remaining <= 0) {
        result.timed_out = true;
        break;
      }
      std::array<pollfd, 2> wait {{{out_open ? fds.fd[0] : -1, POLLIN, 0}, {err_open ? fds.fd[2] : -1, POLLIN, 0}}};
      ::poll(wait.data(), wait.size(), static_cast<int>(std::min<long long>(remaining, 50)));
    }
    // finish() stops the whole process group before reaping, also after a timeout or cancellation.
    result.exit = ownership.finish();
    return result;
  }

  inline json parse_output(const run_result &r) {
    if (!r.started) throw std::invalid_argument("Ludusavi could not be started.");
    if (r.cancelled) throw std::invalid_argument("The operation was cancelled.");
    if (r.timed_out) throw std::invalid_argument("Ludusavi took too long and was stopped.");
    if (r.overflow) throw std::invalid_argument("Ludusavi returned more output than Polaris accepts.");
    auto parsed = json::parse(r.out, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
      auto message = r.err;
      while (!message.empty() && std::isspace(static_cast<unsigned char>(message.back()))) message.pop_back();
      if (message.size() > 300) message.resize(300);
      throw std::invalid_argument(message.empty() ? "Ludusavi did not finish." : "Ludusavi: " + message);
    }
    return parsed;
  }

  // ---------------------------------------------------------------------------------------------
  // Reading Ludusavi's answers

  inline std::string display_path(const std::string &path, const fs::path &home) {
    const auto prefix = home.string();
    if (!prefix.empty() && path.starts_with(prefix + "/")) return "~" + path.substr(prefix.size());
    return path;
  }

  inline const json *game_entry(const json &out, const std::string &title) {
    const auto games = out.find("games");
    if (games == out.end() || !games->is_object()) return nullptr;
    const auto game = games->find(title);
    return game == games->end() ? nullptr : &*game;
  }

  inline bool unknown_title(const json &out, const std::string &title) {
    const auto errors = out.find("errors");
    if (errors == out.end() || !errors->is_object()) return false;
    const auto unknown = errors->find("unknownGames");
    return unknown != errors->end() && unknown->is_array() && std::find(unknown->begin(), unknown->end(), json(title)) != unknown->end();
  }

  /// The files one game's backup or restore covers, with how each compares, newest decision last.
  inline json files_for(const json &out, const std::string &title, const fs::path &home) {
    json files = json::array();
    json result {{"files", files}, {"change", "None"}, {"bytes", 0}, {"count", 0}, {"failed", 0}, {"truncated", false}};
    const auto *game = game_entry(out, title);
    if (!game || !game->is_object()) return result;
    result["change"] = game->value("change", std::string("Unknown"));
    uint64_t bytes = 0;
    size_t count = 0, failed = 0;
    if (const auto entries = game->find("files"); entries != game->end() && entries->is_object()) {
      for (const auto &[path, file] : entries->items()) {
        ++count;
        const auto size = file.value("bytes", uint64_t {0});
        bytes += size;
        const bool did_fail = file.value("failed", false);
        if (did_fail) ++failed;
        if (files.size() < file_list_limit) {
          json row {{"path", display_path(path, home)}, {"bytes", size}, {"change", file.value("change", std::string("Unknown"))},
                    {"ignored", file.value("ignored", false)}, {"failed", did_fail}};
          if (const auto error = file.find("error"); error != file.end() && error->is_object())
            row["error"] = error->value("message", std::string {});
          files.push_back(std::move(row));
        }
      }
    }
    result["files"] = std::move(files);
    result["bytes"] = bytes;
    result["count"] = count;
    result["failed"] = failed;
    result["truncated"] = count > file_list_limit;
    return result;
  }

  inline json backups_for(const json &out, const std::string &title) {
    json list = json::array();
    const auto *game = game_entry(out, title);
    if (!game) return list;
    if (const auto backups = game->find("backups"); backups != game->end() && backups->is_array()) {
      for (const auto &b : *backups) {
        if (!b.is_object() || !b.contains("name") || !b.at("name").is_string() || !b.contains("when") || !b.at("when").is_string()) continue;
        json row {{"name", b.at("name")}, {"when", b.at("when")}, {"locked", b.value("locked", false)}};
        if (b.contains("os") && b.at("os").is_string()) row["os"] = b.at("os");
        if (b.contains("comment") && b.at("comment").is_string()) row["comment"] = b.at("comment");
        list.push_back(std::move(row));
      }
    }
    std::stable_sort(list.begin(), list.end(), [](const json &a, const json &b) {
      return a.at("when").get<std::string>() > b.at("when").get<std::string>();
    });
    return list;
  }

  /// Binds a confirmation to exactly what the player reviewed: access, game, title, folder, version and file list.
  inline std::string review_token(uint64_t revision, const std::string &uuid, const std::string &title, const std::string &destination,
                                  const std::string &backup, const json &files) {
    json paths = json::array();
    for (const auto &f : files.at("files")) paths.push_back(f.at("path"));
    return digest(json::array({"save-backups-v1", revision, uuid, title, destination, backup, paths, files.at("count")}).dump());
  }

  // ---------------------------------------------------------------------------------------------
  // The tool and its saved decisions

  inline const package *tool(const state &s) {
    const auto it = s.packages.find(package_id);
    if (!s.error.empty() || it == s.packages.end() || it->second.info.value("tool", "") != tool_kind) return nullptr;
    return &it->second;
  }

  inline json decisions(const package &p) {
    json st = p.tool_state.is_object() ? p.tool_state : json::object();
    if (!st.contains("keep")) st["keep"] = default_keep;
    if (!st.contains("titles")) st["titles"] = json::object();
    return st;
  }

  inline std::timed_mutex &operation_mutex() {
    static std::timed_mutex mutex;
    return mutex;
  }

  /// Everything a request needs, read under the Library lock before Ludusavi runs.
  struct context_t {
    paths_t paths;
    ludusavi_t ludusavi;
    game_t game;
    bool has_game = false;
    std::function<std::string()> running_uuid;  ///< evaluated again right before a backup or restore
    std::function<const char *(const char *)> getenv = std::getenv;
  };

  inline bool manifest_present(const paths_t &paths) {
    std::error_code ec;
    const auto file = paths.private_dir() / "manifest.yaml";
    return fs::is_regular_file(file, ec) && fs::file_size(file, ec) > 0;
  }

  /// The player's own Ludusavi save-location data, if Ludusavi has downloaded it before.
  inline std::optional<fs::path> installed_manifest(const paths_t &paths, const std::function<const char *(const char *)> &get = std::getenv) {
    std::vector<fs::path> candidates;
    if (const char *xdg = get("XDG_CONFIG_HOME"); xdg && *xdg == '/') candidates.push_back(fs::path(xdg) / "ludusavi/manifest.yaml");
    candidates.push_back(paths.home / ".config/ludusavi/manifest.yaml");
    candidates.push_back(paths.home / ".var/app" / flatpak_id / "config/ludusavi/manifest.yaml");
    std::error_code ec;
    for (const auto &c : candidates)
      if (fs::is_regular_file(c, ec) && fs::file_size(c, ec) > 0 && fs::file_size(c, ec) <= (128u << 20)) return c;
    return std::nullopt;
  }

  inline void prepare_private_dir(const paths_t &paths) {
    std::error_code ec;
    fs::create_directories(paths.private_dir(), ec);
    require(!ec && fs::is_directory(paths.private_dir()), "Polaris can't prepare its Ludusavi settings folder.");
    fs::permissions(paths.appdata / "game-save-backups", fs::perms::owner_all, ec);
    fs::permissions(paths.private_dir(), fs::perms::owner_all, ec);
  }

  inline void write_config(const context_t &ctx, const std::string &destination, int keep) {
    prepare_private_dir(ctx.paths);
    atomic_write(ctx.paths.private_dir() / "config.yaml", config_yaml(destination, keep, roots_for(ctx.game, ctx.paths.home)));
  }

  // The status the page shows. It never runs a backup and never goes online.
  inline json status(const state &s, const context_t &ctx, uint64_t revision_now) {
    json out {{"revision", revision_now}, {"busy", false}};
    const auto *p = tool(s);
    out["installed"] = p != nullptr;
    out["active"] = p && p->active();
    out["ludusavi"] = {{"found", !ctx.ludusavi.exe.empty()}, {"flatpak_only", ctx.ludusavi.exe.empty() && ctx.ludusavi.flatpak}};
    if (!ctx.ludusavi.exe.empty()) {
      const auto r = run({ctx.ludusavi.exe, "--version"}, child_environment(ctx.paths, ctx.getenv), ctx.paths.home, std::chrono::seconds(5));
      auto version = r.out;
      while (!version.empty() && std::isspace(static_cast<unsigned char>(version.back()))) version.pop_back();
      if (version.starts_with("ludusavi ") && plain_text(version, 64)) out["ludusavi"]["version"] = version.substr(9);
      if (r.exit != 0) out["ludusavi"]["found"] = false;
    }
    out["data"] = {{"present", manifest_present(ctx.paths)}, {"installed_copy", installed_manifest(ctx.paths, ctx.getenv).has_value()}};
    json st = p ? decisions(*p) : json::object();
    out["destination"] = st.contains("destination") ? st.at("destination") : json(nullptr);
    out["keep"] = st.value("keep", default_keep);
    if (ctx.has_game) {
      const auto titles = st.value("titles", json::object());
      out["game"] = {{"uuid", ctx.game.uuid}, {"name", ctx.game.name},
                     {"title", titles.contains(ctx.game.uuid) ? titles.at(ctx.game.uuid) : json(nullptr)},
                     {"running", ctx.running_uuid && ctx.running_uuid() == ctx.game.uuid}};
    }
    std::unique_lock probe(operation_mutex(), std::try_to_lock);
    out["busy"] = !probe.owns_lock();
    std::string state = "ready";
    if (!p) state = "not-installed";
    else if (!p->active()) state = "access-off";
    else if (!out.at("ludusavi").at("found").get<bool>()) state = ctx.ludusavi.flatpak ? "ludusavi-flatpak" : "ludusavi-missing";
    else if (!out.at("data").at("present").get<bool>()) state = "data-missing";
    else if (out.at("destination").is_null()) state = "destination-missing";
    else if (ctx.has_game && out.at("game").at("title").is_null()) state = "title-missing";
    out["state"] = state;
    return out;
  }

  /// One confirmed game, folder and title, checked again for the current access before any run.
  struct ready_t {
    std::string title, destination;
    int keep = default_keep;
  };

  inline ready_t require_ready(const state &s, const context_t &ctx, const json &body, bool need_title = true, bool need_destination = true) {
    const auto *p = tool(s);
    require(p && p->active(), "Install Game Save Backups and grant access first.");
    require(body.contains("revision") && body.at("revision").is_number_unsigned() && body.at("revision").get<uint64_t>() == s.revision,
            "Plugin access changed. Review the game again.");
    require(!ctx.ludusavi.exe.empty(), ctx.ludusavi.flatpak ? "Polaris works with the native ludusavi command, not the Flatpak."
                                                           : "Ludusavi isn't installed on this host.");
    require(manifest_present(ctx.paths), "Get Ludusavi's save-location data first.");
    require(ctx.has_game && game_artwork::is_valid_uuid(ctx.game.uuid), "Choose a saved game.");
    const auto st = decisions(*p);
    ready_t ready;
    ready.keep = st.value("keep", default_keep);
    if (need_destination) {
      require(st.contains("destination"), "Choose a folder for the backups first.");
      ready.destination = st.at("destination").get<std::string>();
    }
    if (need_title) {
      const auto &titles = st.at("titles");
      require(titles.contains(ctx.game.uuid), "Choose this game's Ludusavi title first.");
      ready.title = titles.at(ctx.game.uuid).get<std::string>();
    }
    return ready;
  }

  inline std::chrono::milliseconds limit_for(const std::string &action) {
    if (action == "save-backups-backup" || action == "save-backups-restore") return std::chrono::minutes(15);
    if (action == "save-backups-data") return std::chrono::minutes(3);
    return std::chrono::minutes(2);
  }

  // A second backup in the same second would reuse Ludusavi's backup name and replace the first.
  inline void wait_past_newest(const json &backups) {
    if (backups.empty()) return;
    const auto newest = backups.front().at("when").get<std::string>().substr(0, 19);
    for (int i = 0; i < 30; ++i) {
      const auto now = std::time(nullptr);
      std::tm utc {};
      ::gmtime_r(&now, &utc);
      char stamp[32];
      std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &utc);
      if (std::string(stamp) > newest) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  /**
   * One request from the page. `catalog` is the live registry; `body.action` selects the step.
   * Operations that run Ludusavi hold the one operation lock; a second one is refused, never queued.
   */
  inline json handle(registry &catalog, const json &body, const context_t &ctx, const cancel_check &cancelled = {}) {
    const auto action = field_text(body, "action");
    if (action == "save-backups-status") return status(*catalog.snapshot(), ctx, catalog.snapshot()->revision);

    std::unique_lock lock(operation_mutex(), std::try_to_lock);
    require(lock.owns_lock(), "Another save backup or restore is running. Try again when it finishes.");
    const auto snapshot = catalog.snapshot();
    const auto &s = *snapshot;
    const auto env = child_environment(ctx.paths, ctx.getenv);
    const auto cwd = ctx.paths.home;
    const auto timeout = limit_for(action);
    const auto still_current = [&](json out) {
      // Access must not have changed while Ludusavi ran.
      require(catalog.snapshot()->revision == s.revision, "Plugin access changed. Review the game again.");
      out["revision"] = s.revision;
      return out;
    };

    if (action == "save-backups-destination") {
      const auto *p = tool(s);
      require(p && p->active(), "Install Game Save Backups and grant access first.");
      require(body.contains("revision") && body.at("revision").is_number_unsigned(), "Plugin access changed. Review the game again.");
      auto st = decisions(*p);
      st["destination"] = normalize_destination(body.at("path"), ctx.paths);
      st["keep"] = valid_keep(body.value("keep", json(st.value("keep", default_keep))));
      catalog.set_tool_state(body.at("revision").get<uint64_t>(), package_id, tool_kind, st);
      return {{"revision", catalog.snapshot()->revision}, {"destination", st.at("destination")}, {"keep", st.at("keep")}};
    }

    if (action == "save-backups-data") {
      const auto *p = tool(s);
      require(p && p->active(), "Install Game Save Backups and grant access first.");
      require(body.contains("revision") && body.at("revision") == s.revision, "Plugin access changed. Review the game again.");
      require(!ctx.ludusavi.exe.empty(), "Ludusavi isn't installed on this host.");
      prepare_private_dir(ctx.paths);
      const auto source = field_text(body, "source");
      if (source == "installed") {
        const auto from = installed_manifest(ctx.paths, ctx.getenv);
        require(from.has_value(), "Your Ludusavi hasn't downloaded its save-location data on this host.");
        std::ifstream in(*from, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        require(in.good() || in.eof(), "Polaris couldn't read Ludusavi's save-location data.");
        require(!bytes.empty() && bytes.size() <= (128u << 20), "Ludusavi's save-location data is empty or too large.");
        atomic_write(ctx.paths.private_dir() / "manifest.yaml", bytes);
        return still_current({{"data", {{"present", true}, {"source", "installed"}}}});
      }
      require(source == "download", "Choose where to get the save-location data.");
      write_config(ctx, "", default_keep);
      const auto r = run(manifest_update_argv(ctx.ludusavi, ctx.paths), env, cwd, timeout, cancelled, 1u << 20);
      require(!r.cancelled && !r.timed_out, "Downloading the save-location data didn't finish.");
      require(r.exit == 0 && manifest_present(ctx.paths), "Ludusavi couldn't download its save-location data. Check the host's connection.");
      return still_current({{"data", {{"present", true}, {"source", "download"}}}});
    }

    if (action == "save-backups-find") {
      const auto ready = require_ready(s, ctx, body, false, false);
      (void)ready;
      write_config(ctx, "", default_keep);
      const auto out = parse_output(run(find_argv(ctx.ludusavi, ctx.paths, ctx.game), env, cwd, timeout, cancelled, 1u << 20));
      json candidates = json::array();
      if (const auto games = out.find("games"); games != out.end() && games->is_object()) {
        for (const auto &[title, info] : games->items()) {
          if (!plain_text(title, 256)) continue;
          candidates.push_back({{"title", title}, {"score", info.is_object() ? info.value("score", 0.0) : 0.0}});
        }
      }
      std::stable_sort(candidates.begin(), candidates.end(), [](const json &a, const json &b) {
        return a.at("score").get<double>() > b.at("score").get<double>();
      });
      if (candidates.size() > 8) candidates.erase(candidates.begin() + 8, candidates.end());
      return still_current({{"candidates", candidates}, {"name", ctx.game.name}});
    }

    if (action == "save-backups-title") {
      require_ready(s, ctx, body, false, false);
      const auto title = valid_title(body.at("title"));
      write_config(ctx, "", default_keep);
      const auto out = parse_output(run(title_argv(ctx.ludusavi, ctx.paths, title), env, cwd, timeout, cancelled, 1u << 20));
      require(game_entry(out, title) && !unknown_title(out, title), "Ludusavi doesn't know that title.");
      auto st = decisions(*tool(s));
      st["titles"][ctx.game.uuid] = title;
      catalog.set_tool_state(s.revision, package_id, tool_kind, st);
      return {{"revision", catalog.snapshot()->revision}, {"title", title}};
    }

    if (action == "save-backups-forget-title") {
      const auto *p = tool(s);
      require(p && p->active() && ctx.has_game, "Install Game Save Backups and grant access first.");
      require(body.contains("revision") && body.at("revision").is_number_unsigned(), "Plugin access changed. Review the game again.");
      auto st = decisions(*p);
      st["titles"].erase(ctx.game.uuid);
      catalog.set_tool_state(body.at("revision").get<uint64_t>(), package_id, tool_kind, st);
      return {{"revision", catalog.snapshot()->revision}};
    }

    const auto ready = require_ready(s, ctx, body);
    write_config(ctx, ready.destination, ready.keep);
    const auto preview_backup = [&]() {
      const auto out = parse_output(run(backup_argv(ctx.ludusavi, ctx.paths, ready.destination, ready.title, true, ready.keep), env, cwd, timeout, cancelled));
      require(!unknown_title(out, ready.title), "Ludusavi no longer knows this game's title. Choose it again.");
      return files_for(out, ready.title, ctx.paths.home);
    };
    const auto list = [&]() {
      const auto out = parse_output(run(list_argv(ctx.ludusavi, ctx.paths, ready.destination, ready.title), env, cwd, timeout, cancelled, 1u << 20));
      return backups_for(out, ready.title);
    };
    const auto refuse_running = [&]() {
      require(!(ctx.running_uuid && ctx.running_uuid() == ctx.game.uuid), "Close this game before backing up or restoring its saves.");
    };

    if (action == "save-backups-preview") {
      auto files = preview_backup();
      files["review"] = review_token(s.revision, ctx.game.uuid, ready.title, ready.destination, "", files);
      return still_current({{"preview", std::move(files)}, {"title", ready.title}, {"destination", ready.destination}, {"keep", ready.keep}});
    }

    if (action == "save-backups-backup") {
      refuse_running();
      const auto reviewed = field_text(body, "review");
      auto files = preview_backup();
      require(review_token(s.revision, ctx.game.uuid, ready.title, ready.destination, "", files) == reviewed,
              "The save files changed since your preview. Review them again.");
      require(files.at("count").get<size_t>() > 0, "Ludusavi found no save files for this game.");
      if (files.at("change") == "Same") return still_current({{"result", "unchanged"}, {"backups", list()}});
      wait_past_newest(list());
      refuse_running();
      const auto out = parse_output(run(backup_argv(ctx.ludusavi, ctx.paths, ready.destination, ready.title, false, ready.keep), env, cwd, timeout, cancelled));
      auto done = files_for(out, ready.title, ctx.paths.home);
      return still_current({{"result", done.at("failed").get<size_t>() ? "partial" : "backed-up"}, {"files", done}, {"backups", list()}});
    }

    if (action == "save-backups-list") return still_current({{"backups", list()}, {"destination", ready.destination}});

    if (action == "save-backups-restore-preview" || action == "save-backups-restore") {
      const auto backup = valid_backup_name(body.at("backup"));
      const auto versions = list();
      require(std::any_of(versions.begin(), versions.end(), [&](const json &v) { return v.at("name") == backup; }),
              "That backup is no longer in the folder. Choose another.");
      const auto preview = [&]() {
        const auto out = parse_output(run(restore_argv(ctx.ludusavi, ctx.paths, ready.destination, ready.title, backup, true), env, cwd, timeout, cancelled));
        return files_for(out, ready.title, ctx.paths.home);
      };
      auto files = preview();
      const auto token = review_token(s.revision, ctx.game.uuid, ready.title, ready.destination, backup, files);
      if (action == "save-backups-restore-preview") {
        files["review"] = token;
        return still_current({{"preview", std::move(files)}, {"backup", backup}, {"title", ready.title}});
      }
      refuse_running();
      require(field_text(body, "review") == token, "The backup or your saves changed since your preview. Review them again.");
      require(files.at("count").get<size_t>() > 0, "That backup has no files for this game.");
      if (files.at("change") == "Same") return still_current({{"result", "unchanged"}, {"backup", backup}});
      refuse_running();
      const auto out = parse_output(run(restore_argv(ctx.ludusavi, ctx.paths, ready.destination, ready.title, backup, false), env, cwd, timeout, cancelled));
      auto done = files_for(out, ready.title, ctx.paths.home);
      return still_current({{"result", done.at("failed").get<size_t>() ? "partial" : "restored"}, {"files", done}, {"backup", backup}});
    }

    throw std::invalid_argument("Unknown save backup action.");
  }
}  // namespace library_catalog::save_backups

#endif
