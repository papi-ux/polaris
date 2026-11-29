/**
 * @file src/game_library_scanner.cpp
 * @brief Helpers for discovering third-party launcher libraries.
 */
#include "game_library_scanner.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <istream>
#include <iterator>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#if !defined(_WIN32)
  #include <pwd.h>
  #include <sys/types.h>
  #include <unistd.h>
#endif

namespace game_library {
  namespace {
    void append_unique_path(std::vector<std::filesystem::path> &paths, std::filesystem::path path) {
      if (path.empty()) {
        return;
      }

      path = path.lexically_normal();
      if (std::find(paths.begin(), paths.end(), path) == paths.end()) {
        paths.push_back(std::move(path));
      }
    }

    std::string account_home_dir() {
    #if !defined(_WIN32)
      const auto *entry = getpwuid(getuid());
      if (entry && entry->pw_dir && *entry->pw_dir) {
        return entry->pw_dir;
      }
    #endif
      return {};
    }

    std::string trim_copy(std::string_view text) {
      auto begin = text.begin();
      auto end = text.end();

      while (begin != end && std::isspace(static_cast<unsigned char>(*begin))) {
        ++begin;
      }
      while (begin != end && std::isspace(static_cast<unsigned char>(*(end - 1)))) {
        --end;
      }

      return std::string(begin, end);
    }

#ifdef POLARIS_TESTS
    std::string strip_inline_comment(std::string_view value) {
      char quote = '\0';
      bool seen_non_space = false;

      for (std::size_t i = 0; i < value.size(); ++i) {
        const char ch = value[i];
        if (!seen_non_space && std::isspace(static_cast<unsigned char>(ch))) {
          continue;
        }

        if (quote != '\0') {
          if (ch == quote) {
            quote = '\0';
          }
          continue;
        }

        if (!seen_non_space && (ch == '\'' || ch == '"')) {
          quote = ch;
          seen_non_space = true;
          continue;
        }

        seen_non_space = true;
        if (ch == '#' &&
            (i == 0 || std::isspace(static_cast<unsigned char>(value[i - 1])))) {
          return trim_copy(value.substr(0, i));
        }
      }

      return trim_copy(value);
    }

    std::string decode_yaml_scalar(std::string_view raw_value) {
      std::string value = strip_inline_comment(raw_value);
      if (value.size() >= 2) {
        const char first = value.front();
        const char last = value.back();
        if ((first == '\'' && last == '\'') || (first == '"' && last == '"')) {
          value = value.substr(1, value.size() - 2);
        }
      }

      return trim_copy(value);
    }

    std::optional<std::pair<std::string, std::string>> parse_top_level_yaml_scalar(std::string_view raw_line) {
      if (raw_line.empty() || raw_line.front() == '#' ||
          std::isspace(static_cast<unsigned char>(raw_line.front()))) {
        return std::nullopt;
      }

      const auto separator = raw_line.find(':');
      if (separator == std::string_view::npos) {
        return std::nullopt;
      }

      auto key = trim_copy(raw_line.substr(0, separator));
      auto value = decode_yaml_scalar(raw_line.substr(separator + 1));
      if (key.empty() || value.empty()) {
        return std::nullopt;
      }

      return std::make_pair(std::move(key), std::move(value));
    }

    std::string slug_to_name(std::string slug) {
      std::replace(slug.begin(), slug.end(), '-', ' ');
      std::replace(slug.begin(), slug.end(), '_', ' ');
      return slug;
    }

    bool has_supported_image_extension(const std::filesystem::path &path) {
      auto extension = path.extension().string();
      std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
      });

      return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".webp";
    }

    std::string supported_image_path_or_empty(std::string path) {
      path = trim_copy(path);
      if (path.empty() || !has_supported_image_extension(path)) {
        return {};
      }

      return path;
    }

    void append_lutris_image_candidates(
      std::vector<std::filesystem::path> &candidates,
      const std::filesystem::path &root,
      const std::string &slug
    ) {
      const std::array<std::filesystem::path, 8> directories {
        root / "coverart",
        root / "banners",
        root / "icons",
        root / "steam/covers",
        root / "steam/banners",
        root / "steam/header",
        root / "gog/banners",
        root / "ubisoft/covers",
      };
      const std::array<std::string_view, 4> extensions {".jpg", ".jpeg", ".png", ".webp"};

      for (const auto &directory : directories) {
        for (const auto extension : extensions) {
          candidates.emplace_back(directory / (slug + std::string(extension)));
        }
      }
    }

    void append_unique_lutris_games(
      std::vector<lutris_game_t> &games,
      std::set<std::string> &seen_slugs,
      std::vector<lutris_game_t> discovered
    ) {
      for (auto &game : discovered) {
        if (!seen_slugs.insert(game.slug).second) {
          continue;
        }

        games.push_back(std::move(game));
      }
    }

#endif
    constexpr std::string_view heroic_flatpak_app_id = "com.heroicgameslauncher.hgl";
    constexpr std::string_view lutris_flatpak_app_id = "net.lutris.Lutris";

    /**
     * @brief Whether PATH holds an executable by this name.
     *
     * A Flatpak-only host has the launcher installed and no such binary, and asking before
     * spawning keeps the scan from paying for a shell that can only fail.
     */
    bool binary_on_path(std::string_view name) {
    #if defined(_WIN32)
      (void) name;
      return false;
    #else
      const char *path_env = std::getenv("PATH");
      if (!path_env || !*path_env) {
        return false;
      }

      std::string_view remaining(path_env);
      while (true) {
        const auto separator = remaining.find(':');
        const auto entry = remaining.substr(0, separator);
        if (!entry.empty()) {
          const auto candidate = (std::filesystem::path(entry) / name).string();
          if (::access(candidate.c_str(), X_OK) == 0) {
            return true;
          }
        }

        if (separator == std::string_view::npos) {
          return false;
        }
        remaining.remove_prefix(separator + 1);
      }
    #endif
    }

#ifdef POLARIS_TESTS
    struct heroic_config_root_t {
      std::filesystem::path path;
      launcher_install_t install = launcher_install_t::native;
    };

    /** @brief Heroic's config directory for every install we can see, native first. */
    std::vector<heroic_config_root_t> heroic_config_roots(const std::vector<std::filesystem::path> &home_roots) {
      std::vector<heroic_config_root_t> roots;
      std::set<std::filesystem::path> seen;
      const auto append = [&roots, &seen](std::filesystem::path path, launcher_install_t install) {
        if (path.empty()) {
          return;
        }

        path = path.lexically_normal();
        if (seen.insert(path).second) {
          roots.push_back(heroic_config_root_t {std::move(path), install});
        }
      };

      for (const auto &home : home_roots) {
        if (home.empty()) {
          continue;
        }

        append(home / ".config" / "heroic", launcher_install_t::native);
        append(
          home / ".var" / "app" / std::filesystem::path(heroic_flatpak_app_id) / "config" / "heroic",
          launcher_install_t::flatpak
        );
      }

      return roots;
    }

    std::string read_lutris_list_games_json() {
    #ifdef __linux__
      // Flatpak-only hosts have no lutris binary. Their games come from the directory scan,
      // which reads the same YAML out of the Flatpak home instead of shelling out.
      if (!binary_on_path("lutris")) {
        return {};
      }

      std::string output;
      std::array<char, 4096> buffer {};
      FILE *pipe = popen("lutris --list-games --json 2>/dev/null", "r");
      if (!pipe) {
        return output;
      }

      while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
      }
      pclose(pipe);
      return output;
    #else
      return {};
    #endif
    }
#endif
  }  // namespace

  bool is_lutris_slug_safe(const std::string &slug) {
    if (slug.empty()) {
      return false;
    }

    return std::all_of(slug.begin(), slug.end(), [](unsigned char ch) {
      return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.';
    });
  }

  /**
   * @brief Parse a Valve ACF (KeyValues) file for top-level AppState fields.
   */
#ifdef POLARIS_TESTS
  std::map<std::string, std::string> read_steam_manifest(const std::filesystem::path &path) {
    std::map<std::string, std::string> fields;
    std::ifstream file(path);
    if (!file.is_open()) return fields;

    std::string line;
    int depth = 0;
    while (std::getline(file, line)) {
      // Trim
      auto start = line.find_first_not_of(" \t");
      if (start == std::string::npos) continue;
      line = line.substr(start);

      if (line == "{") { depth++; continue; }
      if (line == "}") { depth--; continue; }

      // Only parse top-level key-value pairs (depth == 1, inside AppState)
      if (depth != 1) continue;

      // Parse "key"  "value" format
      if (line.size() < 5 || line[0] != '"') continue;
      auto end_key = line.find('"', 1);
      if (end_key == std::string::npos) continue;
      std::string key = line.substr(1, end_key - 1);

      auto start_val = line.find('"', end_key + 1);
      if (start_val == std::string::npos) continue;
      auto end_val = line.find('"', start_val + 1);
      if (end_val == std::string::npos) continue;
      std::string val = line.substr(start_val + 1, end_val - start_val - 1);

      fields[key] = val;
    }
    return fields;
  }

#endif
  std::vector<std::filesystem::path> library_home_roots(std::string_view runtime_home, std::string_view account_home,
                                                        const std::filesystem::path &home_link_target) {
    std::vector<std::filesystem::path> roots;
    const bool uses_var_home = home_link_target == "var/home" || home_link_target == "/var/home";
    for (const auto value : {runtime_home, account_home}) {
      std::filesystem::path home(value);
      // On Fedora Atomic desktops the system's /home link precedes the player's
      // directory. Keep the catalog's no-follow walk intact beneath the physical root.
      if (uses_var_home) {
        const auto below = home.lexically_normal().lexically_relative("/home");
        if (!below.empty() && below != "." && *below.begin() != "..") {
          home = std::filesystem::path("/var/home") / below;
        }
      }
      append_unique_path(roots, std::move(home));
    }
    return roots;
  }

  std::vector<std::filesystem::path> library_home_roots() {
    const char *home = std::getenv("HOME");
    std::filesystem::path home_link_target;
#ifdef __linux__
    std::error_code ec;
    home_link_target = std::filesystem::read_symlink("/home", ec);
#endif
    return library_home_roots(home ? std::string_view(home) : std::string_view(), account_home_dir(), home_link_target);
  }

  std::string lutris_launch_command(const std::string &slug) {
    return lutris_launch_command(slug, launcher_install_t::native);
  }

  std::string lutris_launch_command(const std::string &slug, launcher_install_t install) {
    const auto uri = "lutris:rungame/" + slug;
    if (install == launcher_install_t::flatpak) {
      return "setsid flatpak run " + std::string(lutris_flatpak_app_id) + " " + uri;
    }

    return "setsid lutris " + uri;
  }

#ifdef POLARIS_TESTS
  std::vector<std::filesystem::path> lutris_game_config_dirs(const std::vector<std::filesystem::path> &home_roots) {
    std::vector<std::filesystem::path> dirs;
    const char *xdg_config_home = std::getenv("XDG_CONFIG_HOME");
    const char *xdg_data_home = std::getenv("XDG_DATA_HOME");
    if (xdg_config_home && *xdg_config_home) {
      append_unique_path(dirs, std::filesystem::path(xdg_config_home) / "lutris" / "games");
    }
    if (xdg_data_home && *xdg_data_home) {
      append_unique_path(dirs, std::filesystem::path(xdg_data_home) / "lutris" / "games");
    }

    for (const auto &home : home_roots) {
      if (home.empty()) {
        continue;
      }

      append_unique_path(dirs, home / ".config" / "lutris" / "games");
      append_unique_path(dirs, home / ".local" / "share" / "lutris" / "games");

      const auto flatpak_home = home / ".var" / "app" / std::filesystem::path(lutris_flatpak_app_id);
      append_unique_path(dirs, flatpak_home / "config" / "lutris" / "games");
      append_unique_path(dirs, flatpak_home / "data" / "lutris" / "games");
    }

    return dirs;
  }

  std::vector<std::filesystem::path> lutris_art_roots(const std::vector<std::filesystem::path> &home_roots) {
    std::vector<std::filesystem::path> roots;
    const char *xdg_data_home = std::getenv("XDG_DATA_HOME");
    const char *xdg_cache_home = std::getenv("XDG_CACHE_HOME");
    if (xdg_data_home && *xdg_data_home) {
      append_unique_path(roots, std::filesystem::path(xdg_data_home) / "lutris");
    }
    if (xdg_cache_home && *xdg_cache_home) {
      append_unique_path(roots, std::filesystem::path(xdg_cache_home) / "lutris");
    }

    for (const auto &home : home_roots) {
      if (home.empty()) {
        continue;
      }

      append_unique_path(roots, home / ".local" / "share" / "lutris");
      append_unique_path(roots, home / ".cache" / "lutris");

      const auto flatpak_home = home / ".var" / "app" / std::filesystem::path(lutris_flatpak_app_id);
      append_unique_path(roots, flatpak_home / "data" / "lutris");
      append_unique_path(roots, flatpak_home / "cache" / "lutris");
    }

    return roots;
  }

#endif
  bool path_is_under_flatpak_app(const std::filesystem::path &path, std::string_view app_id) {
    if (app_id.empty()) {
      return false;
    }

    const auto normalized = path.lexically_normal();
    for (auto part = normalized.begin(); part != normalized.end(); ++part) {
      if (part->string() != ".var") {
        continue;
      }

      const auto app_dir = std::next(part);
      if (app_dir == normalized.end() || app_dir->string() != "app") {
        continue;
      }

      const auto id = std::next(app_dir);
      if (id != normalized.end() && id->string() == app_id) {
        return true;
      }
    }

    return false;
  }

#ifdef POLARIS_TESTS
  std::vector<heroic_library_file_t> heroic_installed_files(const std::vector<std::filesystem::path> &home_roots) {
    std::vector<heroic_library_file_t> files;
    for (const auto &root : heroic_config_roots(home_roots)) {
      files.push_back(heroic_library_file_t {root.path / "gog_store" / "installed.json", "gog", root.install});
      files.push_back(heroic_library_file_t {
        root.path / "legendaryConfig" / "legendary" / "installed.json",
        "epic",
        root.install
      });
    }

    return files;
  }

  std::vector<heroic_library_file_t> heroic_cache_files(const std::vector<std::filesystem::path> &home_roots) {
    std::vector<heroic_library_file_t> files;
    for (const auto &root : heroic_config_roots(home_roots)) {
      files.push_back(heroic_library_file_t {root.path / "store_cache" / "gog_library.json", "gog", root.install});
      files.push_back(heroic_library_file_t {root.path / "store_cache" / "legendary_library.json", "epic", root.install});
      files.push_back(heroic_library_file_t {root.path / "store_cache" / "nile_library.json", "amazon", root.install});
      files.push_back(heroic_library_file_t {root.path / "sideload_apps" / "library.json", "sideload", root.install});
    }

    return files;
  }

#endif
  std::string normalize_heroic_platform(std::string_view platform, bool linux_native) {
    std::string lowered;
    lowered.reserve(platform.size());
    for (const char c : platform) {
      lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    if (lowered == "windows" || lowered == "win32" || lowered == "win64") {
      return "windows";
    }
    if (lowered == "linux") {
      return "linux";
    }
    if (lowered == "mac" || lowered == "macos" || lowered == "osx") {
      return "mac";
    }

    // Heroic does not always record a platform. The native flag is the only
    // other thing it tells us, and silence is better than a guess.
    return linux_native ? "linux" : std::string {};
  }

  heroic_runtime_t heroic_runtime_from_config(std::string_view wine_type, std::string_view wine_name, std::string_view platform) {
    heroic_runtime_t runtime;
    runtime.platform = std::string {platform};

    if (platform == "linux") {
      runtime.runtime = "native";
      return runtime;
    }

    std::string lowered;
    lowered.reserve(wine_type.size());
    for (const char c : wine_type) {
      lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    if (lowered == "proton") {
      runtime.runtime = "proton";
    } else if (lowered == "wine" || lowered == "crossover" || lowered == "toolkit") {
      runtime.runtime = "wine";
    } else {
      return runtime;
    }

    runtime.runtime_name = std::string {wine_name};
    return runtime;
  }

  /// Walks up to the directory that holds GamesConfig; see the header for why.
#ifdef POLARIS_TESTS
  std::filesystem::path heroic_config_root_for_library(const std::filesystem::path &library_path) {
    std::error_code ec;
    auto directory = library_path.parent_path();
    for (int depth = 0; depth < 4 && !directory.empty(); ++depth) {
      if (std::filesystem::is_directory(directory / "GamesConfig", ec) && !ec) {
        return directory;
      }
      directory = directory.parent_path();
    }

    return {};
  }

  /**
   * @brief Read the runtime Heroic recorded for one title.
   *
   * Heroic keeps the wine or proton choice per game in GamesConfig/<app>.json,
   * not in the library file, so the platform alone cannot say what will run.
   * A missing or unreadable config yields no runtime rather than a guess.
   */
  heroic_runtime_t heroic_runtime_for_app(
    const std::filesystem::path &config_root,
    const std::string &app_name,
    const std::string &platform
  ) {
    if (platform == "linux") {
      return heroic_runtime_from_config({}, {}, platform);
    }

    std::error_code ec;
    const auto config_path = config_root / "GamesConfig" / (app_name + ".json");
    if (!std::filesystem::is_regular_file(config_path, ec) || ec) {
      return heroic_runtime_from_config({}, {}, platform);
    }

    std::ifstream file {config_path};
    if (!file) {
      return heroic_runtime_from_config({}, {}, platform);
    }

    nlohmann::json parsed = nlohmann::json::parse(file, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
      return heroic_runtime_from_config({}, {}, platform);
    }

    // The file is keyed by app name, with the settings nested underneath.
    const auto settings = parsed.contains(app_name) && parsed[app_name].is_object() ? parsed[app_name] : parsed;
    if (!settings.contains("wineVersion") || !settings["wineVersion"].is_object()) {
      return heroic_runtime_from_config({}, {}, platform);
    }

    const auto &wine = settings["wineVersion"];
    const auto type = wine.contains("type") && wine["type"].is_string() ? wine["type"].get<std::string>() : std::string {};
    const auto name = wine.contains("name") && wine["name"].is_string() ? wine["name"].get<std::string>() : std::string {};
    return heroic_runtime_from_config(type, name, platform);
  }

#endif
  std::string heroic_install_name(launcher_install_t install) {
    return install == launcher_install_t::flatpak ? "flatpak" : "native";
  }

  std::optional<launcher_install_t> heroic_install_from_name(std::string_view install) {
    if (install == "native") {
      return launcher_install_t::native;
    }
    if (install == "flatpak") {
      return launcher_install_t::flatpak;
    }
    return std::nullopt;
  }

  std::string heroic_runner_for_store(std::string_view store) {
    if (store == "gog") {
      return "gog";
    }
    if (store == "epic") {
      return "legendary";
    }
    if (store == "amazon") {
      return "nile";
    }
    if (store == "sideload") {
      return "sideload";
    }
    return {};
  }

  std::optional<heroic_game_t> heroic_game_from_metadata(
    const std::string &app_name,
    const std::string &store,
    const std::string &runner,
    std::string_view install_name
  ) {
    const auto install = heroic_install_from_name(install_name);
    const auto expected_runner = heroic_runner_for_store(store);
    if (!install || expected_runner.empty() || runner != expected_runner ||
        !is_heroic_app_name_safe(app_name)) {
      return std::nullopt;
    }

    const auto command = heroic_launch_command(store, app_name, *install);
    if (command.empty()) {
      return std::nullopt;
    }

    return heroic_game_t {
      .app_name = app_name,
      .store = store,
      .runner = runner,
      .install = *install,
      .command = command,
    };
  }

  bool is_heroic_app_name_safe(const std::string &app_name) {
    if (app_name.empty()) {
      return false;
    }

    return std::all_of(app_name.begin(), app_name.end(), [](unsigned char ch) {
      return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.';
    });
  }

  std::string heroic_launch_command(const std::string &store, const std::string &app_name, launcher_install_t install) {
    // appName reaches a shell through the app's launch command. The store is never
    // interpolated: only the explicit Polaris store-to-Heroic-runner mapping is accepted.
    const auto runner = heroic_runner_for_store(store);
    if (runner.empty() || !is_heroic_app_name_safe(app_name)) {
      return {};
    }

    // Heroic's current shortcut contract is a query URI. Quote it because '&' is a shell
    // operator; the strict app-name and runner alphabets make the single quotes final.
    const auto uri = "'heroic://launch?appName=" + app_name + "&runner=" + runner + "'";
    if (install == launcher_install_t::flatpak) {
      // Let Heroic finish its normal visible cold-start activation before it dispatches
      // the protocol URL. Hiding the Flatpak with Electron CLI flags can leave users on
      // the streamed desktop with no game and no launcher error to act on.
      return "setsid flatpak run " + std::string(heroic_flatpak_app_id) +
             " " + uri;
    }

    return "setsid heroic --no-gui --no-sandbox " + uri;
  }

  std::string heroic_launcher_command(launcher_install_t install) {
    if (install == launcher_install_t::flatpak) {
      return "setsid flatpak run " + std::string(heroic_flatpak_app_id);
    }

    // No --no-gui here, unlike a game launch: opening the launcher is the point.
    return "setsid heroic";
  }

  std::vector<std::string> heroic_launch_commands_for_install(
    const std::string &store,
    const std::string &app_name,
    launcher_install_t install
  ) {
    std::vector<std::string> commands;
    auto command = heroic_launch_command(store, app_name, install);
    if (command.empty()) {
      return commands;
    }
    commands.push_back(std::move(command));

    // Older Polaris versions never emitted launch commands for these stores. Do not treat
    // a user-written legacy-looking command as an import to migrate or deduplicate.
    if (store != "gog" && store != "epic") return commands;

    if (install == launcher_install_t::flatpak) {
      const auto runner = heroic_runner_for_store(store);
      const auto query_uri = "'heroic://launch?appName=" + app_name + "&runner=" + runner + "'";
      // Polaris v1.4.0 initially forced a hidden Flatpak cold start. Retain that exact
      // generated form only for deduplication and the bounded apps.json migration.
      commands.push_back(
        "setsid flatpak run " + std::string(heroic_flatpak_app_id) +
        " --no-gui --no-sandbox " + query_uri
      );
    }

    // Polaris v1.3.13 and earlier emitted Heroic's path-style URI. Keep the exact
    // install-specific form solely for deduplication/migration.
    const auto legacy_uri = "heroic://launch/" + store + "/" + app_name;
    if (install == launcher_install_t::flatpak) {
      commands.push_back("setsid flatpak run " + std::string(heroic_flatpak_app_id) + " " + legacy_uri);
    } else {
      commands.push_back("setsid heroic " + legacy_uri);
    }

    return commands;
  }

  std::vector<std::string> heroic_launch_commands(const std::string &store, const std::string &app_name) {
    std::vector<std::string> commands;
    std::vector<std::string> older_forms;
    for (const auto install : {launcher_install_t::native, launcher_install_t::flatpak}) {
      auto forms = heroic_launch_commands_for_install(store, app_name, install);
      if (forms.empty()) {
        continue;
      }
      commands.push_back(std::move(forms.front()));
      older_forms.insert(
        older_forms.end(),
        std::make_move_iterator(forms.begin() + 1),
        std::make_move_iterator(forms.end())
      );
    }
    commands.insert(
      commands.end(),
      std::make_move_iterator(older_forms.begin()),
      std::make_move_iterator(older_forms.end())
    );
    return commands;
  }

  std::optional<heroic_game_t> parse_legacy_heroic_launch_command(std::string_view command) {
    constexpr std::string_view native_prefix = "setsid heroic heroic://launch/";
    constexpr std::string_view flatpak_prefix =
      "setsid flatpak run com.heroicgameslauncher.hgl heroic://launch/";

    launcher_install_t install;
    if (command.starts_with(native_prefix)) {
      install = launcher_install_t::native;
      command.remove_prefix(native_prefix.size());
    } else if (command.starts_with(flatpak_prefix)) {
      install = launcher_install_t::flatpak;
      command.remove_prefix(flatpak_prefix.size());
    } else {
      return std::nullopt;
    }

    const auto separator = command.find('/');
    if (separator == std::string_view::npos || command.find('/', separator + 1) != std::string_view::npos) {
      return std::nullopt;
    }

    const std::string store {command.substr(0, separator)};
    const std::string app_name {command.substr(separator + 1)};
    if (store != "gog" && store != "epic") return std::nullopt;
    const auto runner = heroic_runner_for_store(store);
    if (runner.empty() || !is_heroic_app_name_safe(app_name)) {
      return std::nullopt;
    }

    return heroic_game_t {
      .app_name = app_name,
      .store = store,
      .runner = runner,
      .install = install,
      .command = heroic_launch_command(store, app_name, install),
    };
  }

#ifdef POLARIS_TESTS
  namespace {
    std::optional<heroic_game_t> make_heroic_game(
      const std::string &app_name,
      const std::string &title,
      const std::string &store,
      launcher_install_t install,
      std::string poster_url = {},
      std::string hero_url = {},
      heroic_runtime_t runtime = {}
    ) {
      const auto runner = heroic_runner_for_store(store);
      const auto command = heroic_launch_command(store, app_name, install);
      if (title.empty() || runner.empty() || command.empty()) {
        return std::nullopt;
      }

      return heroic_game_t {
        .name = title,
        .app_name = app_name,
        .store = store,
        .runner = runner,
        .install = install,
        .command = command,
        .poster_url = std::move(poster_url),
        .hero_url = std::move(hero_url),
        .platform = std::move(runtime.platform),
        .runtime = std::move(runtime.runtime),
        .runtime_name = std::move(runtime.runtime_name),
      };
    }

    std::optional<heroic_game_t> parse_legendary_entry(
      const nlohmann::json &entry,
      const std::string &fallback_app_name,
      launcher_install_t install,
      bool from_cache
    ) {
      if (!entry.is_object()) {
        return std::nullopt;
      }

      if (from_cache && (!entry.contains("is_installed") ||
                         !entry["is_installed"].is_boolean() ||
                         !entry["is_installed"].get<bool>())) {
        return std::nullopt;
      }
      if (!entry.contains("app_name") || !entry["app_name"].is_string() ||
          !entry.contains("title") || !entry["title"].is_string() ||
          (entry.contains("is_dlc") && !entry["is_dlc"].is_boolean())) {
        return std::nullopt;
      }
      if (entry.contains("is_dlc") && entry["is_dlc"].get<bool>()) {
        return std::nullopt;
      }
      if (!from_cache && !entry.contains("is_dlc")) {
        return std::nullopt;
      }
      if (from_cache) {
        if (!entry.contains("install") || !entry["install"].is_object() ||
            !entry["install"].contains("is_dlc") || !entry["install"]["is_dlc"].is_boolean() ||
            entry["install"]["is_dlc"].get<bool>()) {
          return std::nullopt;
        }
      }
      const auto app_name = entry["app_name"].get<std::string>();
      if (!fallback_app_name.empty() && app_name != fallback_app_name) {
        return std::nullopt;
      }

      // Heroic records the installed platform under install, and flags Linux
      // native titles separately. Neither is guaranteed to be present.
      // The store cache nests the platform under install; legendary's own
      // installed.json puts it at the top level. Accept either.
      auto installed_platform = entry.contains("install") && entry["install"].is_object() &&
                                    entry["install"].contains("platform") &&
                                    entry["install"]["platform"].is_string() ?
                                  entry["install"]["platform"].get<std::string>() :
                                  std::string {};
      if (installed_platform.empty() && entry.contains("platform") && entry["platform"].is_string()) {
        installed_platform = entry["platform"].get<std::string>();
      }
      const auto linux_native = entry.contains("is_linux_native") && entry["is_linux_native"].is_boolean() &&
                                entry["is_linux_native"].get<bool>();

      heroic_runtime_t runtime;
      runtime.platform = normalize_heroic_platform(installed_platform, linux_native);

      return make_heroic_game(
        app_name,
        entry["title"].get<std::string>(),
        "epic",
        install,
        entry.value("art_square", ""),
        entry.value("art_cover", ""),
        std::move(runtime)
      );
    }

    std::optional<heroic_game_t> parse_additional_heroic_cache_entry(
      const nlohmann::json &entry,
      const std::string &store,
      launcher_install_t install
    ) {
      if (!entry.is_object() || !entry.contains("is_installed") ||
          !entry["is_installed"].is_boolean() || !entry["is_installed"].get<bool>() ||
          !entry.contains("install") || !entry["install"].is_object()) {
        return std::nullopt;
      }
      const auto text = [](const nlohmann::json &value, const char *key) -> std::string {
        const auto field = value.find(key);
        return field != value.end() && field->is_string() ? field->get<std::string>() : std::string {};
      };
      if (text(entry, "runner") != heroic_runner_for_store(store)) return std::nullopt;
      const auto &details = entry["install"];
      // Nile's cache omits is_dlc; sideloaded entries explicitly set it false. A positive or
      // malformed DLC marker in either location cannot turn into a launchable library entry.
      for (const auto *value : {&entry, &details}) {
        const auto dlc = value->find("is_dlc");
        if (dlc != value->end() && (!dlc->is_boolean() || dlc->get<bool>())) return std::nullopt;
      }
      const auto platform = normalize_heroic_platform(text(details, "platform"), false);
      return make_heroic_game(text(entry, "app_name"), text(entry, "title"), store, install,
        text(entry, "art_square"), text(entry, "art_cover"), heroic_runtime_from_config({}, {}, platform));
    }
  }  // namespace

  std::vector<heroic_game_t> parse_heroic_installed_json(
    std::string_view json_payload,
    const std::string &store,
    launcher_install_t install
  ) {
    std::vector<heroic_game_t> games;
    if (store != "epic") {
      return games;
    }

    try {
      const auto data = nlohmann::json::parse(json_payload);
      if (data.is_object()) {
        // Legendary keys its installed object by app name and repeats that identity in
        // each current InstalledJsonMetadata value. Require both to match.
        for (const auto &[app_name, entry] : data.items()) {
          if (auto game = parse_legendary_entry(entry, app_name, install, false)) {
            games.push_back(std::move(*game));
          }
        }
      }
    } catch (...) {
      games.clear();
    }
    return games;
  }

  std::vector<heroic_game_t> parse_heroic_gog_library_json(
    std::string_view installed_json_payload,
    std::string_view library_json_payload,
    launcher_install_t install
  ) {
    std::vector<heroic_game_t> games;
    try {
      const auto installed_data = nlohmann::json::parse(installed_json_payload);
      if (!installed_data.is_object() || !installed_data.contains("installed") ||
          !installed_data["installed"].is_array()) {
        return games;
      }

      std::map<std::string, std::string> installed_platforms;
      for (const auto &entry : installed_data["installed"]) {
        if (!entry.is_object() || !entry.contains("appName") || !entry["appName"].is_string() ||
            !entry.contains("is_dlc") || !entry["is_dlc"].is_boolean() || entry["is_dlc"].get<bool>()) {
          continue;
        }

        auto app_name = entry["appName"].get<std::string>();
        if (is_heroic_app_name_safe(app_name)) {
          const auto platform = entry.find("platform");
          installed_platforms.emplace(std::move(app_name), normalize_heroic_platform(
            platform != entry.end() && platform->is_string() ? platform->get<std::string>() : "", false));
        }
      }

      const auto library_data = nlohmann::json::parse(library_json_payload);
      if (!library_data.is_object() || !library_data.contains("games") || !library_data["games"].is_array()) {
        return games;
      }

      std::set<std::string> emitted_app_names;
      for (const auto &entry : library_data["games"]) {
        if (!entry.is_object() || !entry.contains("app_name") || !entry["app_name"].is_string() ||
            !entry.contains("title") || !entry["title"].is_string() ||
            !entry.contains("install") || !entry["install"].is_object() ||
            !entry["install"].contains("is_dlc") || !entry["install"]["is_dlc"].is_boolean() ||
            entry["install"]["is_dlc"].get<bool>()) {
          continue;
        }

        const auto app_name = entry["app_name"].get<std::string>();
        if (installed_platforms.count(app_name) == 0 || !emitted_app_names.insert(app_name).second) {
          continue;
        }

        if (auto game = make_heroic_game(
              app_name,
              entry["title"].get<std::string>(),
              "gog",
              install,
              entry.value("art_square", ""),
              entry.value("art_cover", ""),
              heroic_runtime_from_config({}, {}, installed_platforms.at(app_name))
            )) {
          games.push_back(std::move(*game));
        }
      }
    } catch (...) {
      games.clear();
    }
    return games;
  }

  std::vector<heroic_game_t> parse_heroic_cache_json(
    std::string_view json_payload,
    const std::string &store,
    launcher_install_t install
  ) {
    std::vector<heroic_game_t> games;
    if (store != "epic" && store != "amazon" && store != "sideload") {
      return games;
    }

    try {
      const auto data = nlohmann::json::parse(json_payload);
      const auto key = store == "sideload" ? "games" : "library";
      if (!data.is_object() || !data.contains(key) || !data[key].is_array()) {
        return games;
      }

      for (const auto &entry : data[key]) {
        if (auto game = store == "epic" ? parse_legendary_entry(entry, "", install, true) :
                                         parse_additional_heroic_cache_entry(entry, store, install)) {
          games.push_back(std::move(*game));
        }
      }
    } catch (...) {
      games.clear();
    }
    return games;
  }

  std::optional<heroic_game_t> find_heroic_cached_game(
    const std::vector<std::filesystem::path> &home_roots,
    const std::string &app_name,
    const std::string &store,
    launcher_install_t install
  ) {
    if ((store != "epic" && store != "amazon" && store != "sideload") || !is_heroic_app_name_safe(app_name)) {
      return std::nullopt;
    }

    for (const auto &library : heroic_cache_files(home_roots)) {
      if (library.store != store || library.install != install) {
        continue;
      }

      std::ifstream file(library.path);
      if (!file) {
        continue;
      }
      std::stringstream payload;
      payload << file.rdbuf();
      for (auto &entry : parse_heroic_cache_json(payload.str(), store, install)) {
        if (entry.app_name == app_name) {
          return entry;
        }
      }
    }

    return std::nullopt;
  }

  const heroic_sources_t &all_heroic_sources() {
    static const auto sources = [] {
      heroic_sources_t result;
      for (const auto *store : {"epic", "gog", "amazon", "sideload"}) {
        result.emplace(store, launcher_install_t::native);
        result.emplace(store, launcher_install_t::flatpak);
      }
      return result;
    }();
    return sources;
  }

  namespace {
    // Match cache metadata only within the same home, store and installation.
    // Installed manifests take precedence over cache-only records across installs.
    std::vector<heroic_game_t> heroic_candidates(const std::vector<std::filesystem::path> &homes,
                                                  const heroic_sources_t &sources) {
      std::vector<heroic_game_t> installed, cached;
      const auto read = [](const std::filesystem::path &path) -> std::string {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec || size > 64 * 1024 * 1024) return {};
        std::ifstream in(path, std::ios::binary);
        std::string bytes(static_cast<size_t>(size), '\0');
        return in.read(bytes.data(), static_cast<std::streamsize>(size)) ? bytes : std::string {};
      };
      for (const auto &home : homes) {
        for (const auto &root : heroic_config_roots({home})) {
          std::map<std::pair<std::string, std::string>, heroic_game_t> cache;
          for (const auto &file : heroic_cache_files({home})) {
            if (file.install != root.install || file.store == "gog" || !sources.contains({file.store, file.install})) continue;
            for (auto &game : parse_heroic_cache_json(read(file.path), file.store, root.install)) {
              const auto key = std::make_pair(game.store, game.app_name);
              cache.emplace(key, std::move(game));
            }
          }
          const auto add = [&](std::vector<heroic_game_t> &out, heroic_game_t game) {
            auto runtime = heroic_runtime_for_app(root.path, game.app_name, game.platform);
            game.runtime = std::move(runtime.runtime);
            game.runtime_name = std::move(runtime.runtime_name);
            out.push_back(std::move(game));
          };
          for (const auto &file : heroic_installed_files({home})) {
            if (file.install != root.install || !sources.contains({file.store, file.install})) continue;
            const auto bytes = read(file.path);
            auto games = file.store == "gog" ?
              parse_heroic_gog_library_json(bytes, read(root.path / "store_cache" / "gog_library.json"), root.install) :
              parse_heroic_installed_json(bytes, file.store, root.install);
            for (auto &game : games) {
              if (auto it = cache.find({game.store, game.app_name}); it != cache.end()) {
                if (game.poster_url.empty()) game.poster_url = it->second.poster_url;
                if (game.hero_url.empty()) game.hero_url = it->second.hero_url;
                if (game.platform.empty()) game.platform = it->second.platform;
                cache.erase(it);
              }
              add(installed, std::move(game));
            }
          }
          for (auto &[key, game] : cache) add(cached, std::move(game));
        }
      }
      installed.insert(installed.end(), std::make_move_iterator(cached.begin()), std::make_move_iterator(cached.end()));
      return installed;
    }
  }

  std::vector<heroic_game_t> scan_heroic_games(const std::vector<std::filesystem::path> &homes,
                                               const heroic_sources_t &sources) {
    auto games = heroic_candidates(homes, sources);
    std::set<std::pair<std::string, std::string>> seen;
    std::erase_if(games, [&](const auto &g) { return !seen.emplace(g.store, g.app_name).second; });
    return games;
  }

  heroic_runtime_snapshot_t read_heroic_runtime_snapshot(const std::vector<std::filesystem::path> &homes,
                                                         const heroic_sources_t &sources) {
    heroic_runtime_snapshot_t snapshot;
    for (const auto &g : heroic_candidates(homes, sources)) {
      snapshot.emplace(std::make_tuple(g.install, g.store, g.app_name), heroic_runtime_t {g.platform, g.runtime, g.runtime_name});
    }
    return snapshot;
  }

  heroic_runtime_snapshot_t heroic_runtime_snapshot(const heroic_sources_t &sources) {
    static std::mutex guard;
    static heroic_sources_t cached_sources;
    static heroic_runtime_snapshot_t cached;
    static std::chrono::steady_clock::time_point read_at {};
    const std::lock_guard lock {guard};
    const auto now = std::chrono::steady_clock::now();
    if (sources != cached_sources || read_at == std::chrono::steady_clock::time_point {} || now - read_at >= std::chrono::seconds(30)) {
      cached = read_heroic_runtime_snapshot(library_home_roots(), sources);
      cached_sources = sources;
      read_at = now;
    }
    return cached;
  }

  std::string find_lutris_image_path(const std::string &slug, const std::vector<std::filesystem::path> &lutris_roots) {
    if (!is_lutris_slug_safe(slug)) {
      return {};
    }

    std::vector<std::filesystem::path> candidates;
    std::set<std::filesystem::path> seen_roots;
    for (const auto &root : lutris_roots) {
      if (root.empty() || !seen_roots.insert(root).second) {
        continue;
      }

      append_lutris_image_candidates(candidates, root, slug);
    }

    for (const auto &candidate : candidates) {
      std::error_code ec;
      if (has_supported_image_extension(candidate) &&
          std::filesystem::is_regular_file(candidate, ec)) {
        return candidate.string();
      }
    }

    return {};
  }

#endif
  std::vector<std::filesystem::path> steam_data_roots(const std::vector<std::filesystem::path> &home_roots) {
    std::vector<std::filesystem::path> roots;
    const auto add = [&roots](std::filesystem::path candidate) {
      if (std::find(roots.begin(), roots.end(), candidate) == roots.end()) {
        roots.push_back(std::move(candidate));
      }
    };
    for (const auto &home : home_roots) {
      if (home.empty()) {
        continue;
      }
      add(home / ".steam" / "steam");
      add(home / ".local" / "share" / "Steam");
      add(home / ".var" / "app" / "com.valvesoftware.Steam" / ".local" / "share" / "Steam");
    }
    return roots;
  }

#ifdef POLARIS_TESTS
  namespace {
    // appinfo.vdf versions, per SteamDatabase/SteamAppInfo: v40 adds a second hash to each entry and
    // v41 moves every key name into a string table at the end of the file.
    constexpr std::uint32_t k_appinfo_v39 = 0x07564427;
    constexpr std::uint32_t k_appinfo_v40 = 0x07564428;
    constexpr std::uint32_t k_appinfo_v41 = 0x07564429;
    constexpr std::uint32_t k_appinfo_max_entry_bytes = 64 * 1024 * 1024;
    constexpr std::uint32_t k_appinfo_max_strings = 4 * 1024 * 1024;
    constexpr int k_appinfo_max_depth = 32;

    template<class T>
    bool read_little_endian(std::istream &in, T &value) {
      std::array<unsigned char, sizeof(T)> bytes {};
      if (!in.read(reinterpret_cast<char *>(bytes.data()), bytes.size())) {
        return false;
      }
      value = 0;
      for (std::size_t i = 0; i < bytes.size(); ++i) {
        value = static_cast<T>(value | (static_cast<T>(bytes[i]) << (8 * i)));
      }
      return true;
    }

    /// The fields of one launch option that decide whether Steam can offer it.
    struct appinfo_launch_option_t {
      std::string oslist;
      std::string osarch;
      std::string steamdeck;
      bool conditional = false;

      /// Steam's key case varies between titles: Hades writes BetaKey.
      void note(std::string_view key, std::string value) {
        std::string name {key};
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "oslist") {
          oslist = std::move(value);
        } else if (name == "osarch") {
          osarch = std::move(value);
        } else if (name == "steamdeck") {
          steamdeck = std::move(value);
        } else if ((name == "betakey" || name == "ownsdlc") && !value.empty()) {
          conditional = true;
        }
      }
    };

    /// Walks one entry's binary key/values in memory, keeping only config/launch.
    class appinfo_entry_reader_t {
    public:
      appinfo_entry_reader_t(std::string_view bytes, const std::vector<std::string> *strings):
          bytes_ {bytes},
          strings_ {strings} {
      }

      std::optional<std::vector<appinfo_launch_option_t>> launch_options() {
        std::vector<appinfo_launch_option_t> options;
        if (!read_map(0, {}, options)) {
          return std::nullopt;
        }
        return options;
      }

    private:
      enum class where_t { none, appinfo, config, launch, option, option_config };

      bool take_byte(unsigned char &value) {
        if (at_ >= bytes_.size()) {
          return false;
        }
        value = static_cast<unsigned char>(bytes_[at_++]);
        return true;
      }

      bool take_text(std::string &text) {
        const auto end = bytes_.find('\0', at_);
        if (end == std::string_view::npos) {
          return false;
        }
        text = std::string {bytes_.substr(at_, end - at_)};
        at_ = end + 1;
        return true;
      }

      bool skip(std::size_t count) {
        if (bytes_.size() - at_ < count) {
          return false;
        }
        at_ += count;
        return true;
      }

      bool take_name(std::string &name) {
        if (!strings_) {
          return take_text(name);
        }
        if (bytes_.size() - at_ < 4) {
          return false;
        }
        std::uint32_t index = 0;
        for (int i = 0; i < 4; ++i) {
          index |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes_[at_ + i])) << (8 * i);
        }
        at_ += 4;
        if (index >= strings_->size()) {
          return false;
        }
        name = (*strings_)[index];
        return true;
      }

      static where_t child_of(where_t parent, std::string_view name, int depth) {
        if (depth == 0 && name == "appinfo") return where_t::appinfo;
        if (parent == where_t::appinfo && name == "config") return where_t::config;
        if (parent == where_t::config && name == "launch") return where_t::launch;
        if (parent == where_t::launch) return where_t::option;
        if (parent == where_t::option && name == "config") return where_t::option_config;
        return where_t::none;
      }

      bool read_map(int depth, where_t where, std::vector<appinfo_launch_option_t> &options) {
        if (depth > k_appinfo_max_depth) {
          return false;
        }
        while (true) {
          unsigned char type = 0;
          if (!take_byte(type)) {
            // Steam ends the top level at the entry's size; a nested map has to close itself.
            return depth == 0;
          }
          if (type == 0x08) {
            return true;
          }
          std::string name;
          if (!take_name(name)) {
            return false;
          }
          switch (type) {
            case 0x00: {
              const auto child = child_of(where, name, depth);
              if (child == where_t::option) {
                options.emplace_back();
              }
              if (!read_map(depth + 1, child, options)) {
                return false;
              }
              break;
            }
            case 0x01: {
              std::string value;
              if (!take_text(value)) {
                return false;
              }
              if (where == where_t::option_config && !options.empty()) {
                options.back().note(name, std::move(value));
              }
              break;
            }
            case 0x02: {  // int32
              if (bytes_.size() - at_ < 4) {
                return false;
              }
              std::uint32_t value = 0;
              for (int i = 0; i < 4; ++i) {
                value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes_[at_ + i])) << (8 * i);
              }
              at_ += 4;
              if (where == where_t::option_config && !options.empty()) {
                options.back().note(name, std::to_string(static_cast<std::int32_t>(value)));
              }
              break;
            }
            case 0x03:  // float
            case 0x04:  // pointer
            case 0x06:  // color
              if (!skip(4)) {
                return false;
              }
              break;
            case 0x07:  // uint64
            case 0x0a:  // int64
              if (!skip(8)) {
                return false;
              }
              break;
            default:
              return false;
          }
        }
      }

      std::string_view bytes_;
      const std::vector<std::string> *strings_;
      std::size_t at_ = 0;
    };

    bool oslist_names(std::string_view oslist, std::string_view os) {
      if (oslist.empty()) {
        return true;
      }
      std::string lower {oslist};
      std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return lower.find(os) != std::string::npos;
    }

    // Hades lists 18 launch options and Steam offered three of them on a 64-bit desktop: those that
    // need no beta branch, are not for macOS or 32-bit systems, and are not Steam Deck's own.
    int offered_launch_options(const std::vector<appinfo_launch_option_t> &options) {
      int offered = 0;
      for (const std::string_view os : {"windows", "linux"}) {
        for (const std::string_view steam_deck : {"0", "1"}) {
          int count = 0;
          for (const auto &option : options) {
            if (!option.conditional && option.osarch != "32" && oslist_names(option.oslist, os) &&
                (option.steamdeck.empty() || option.steamdeck == steam_deck)) {
              ++count;
            }
          }
          offered = std::max(offered, count);
        }
      }
      return offered;
    }

    std::optional<std::vector<std::string>> read_appinfo_strings(std::istream &in, std::int64_t offset) {
      const auto resume = in.tellg();
      in.seekg(offset);
      std::uint32_t count = 0;
      if (offset <= 0 || !in || !read_little_endian(in, count) || count > k_appinfo_max_strings) {
        return std::nullopt;
      }
      std::vector<std::string> strings;
      strings.reserve(count);
      for (std::uint32_t i = 0; i < count; ++i) {
        std::string text;
        if (!std::getline(in, text, '\0')) {
          return std::nullopt;
        }
        strings.push_back(std::move(text));
      }
      in.clear();
      in.seekg(resume);
      return strings;
    }
  }  // namespace

  std::map<std::string, int> parse_steam_launch_option_counts(std::istream &appinfo, const std::set<std::string> &appids) {
    std::map<std::string, int> counts;
    std::uint32_t magic = 0;
    std::uint32_t universe = 0;
    if (appids.empty() || !read_little_endian(appinfo, magic) || !read_little_endian(appinfo, universe)) {
      return counts;
    }
    if (magic != k_appinfo_v39 && magic != k_appinfo_v40 && magic != k_appinfo_v41) {
      return counts;
    }
    std::int64_t strings_offset = 0;
    if (magic == k_appinfo_v41 && !read_little_endian(appinfo, strings_offset)) {
      return counts;
    }
    // Read once a title asked for turns up, so a library with none of them costs only the skips.
    std::optional<std::vector<std::string>> strings;
    const std::size_t after_size = 4 + 4 + 8 + 20 + 4 + (magic == k_appinfo_v39 ? 0 : 20);

    while (counts.size() < appids.size()) {
      std::uint32_t appid = 0;
      std::uint32_t size = 0;
      if (!read_little_endian(appinfo, appid) || appid == 0 || !read_little_endian(appinfo, size) || size < after_size) {
        break;
      }
      const auto name = std::to_string(appid);
      if (!appids.contains(name)) {
        appinfo.seekg(size, std::ios::cur);
        if (!appinfo) {
          break;
        }
        continue;
      }
      if (size > k_appinfo_max_entry_bytes) {
        break;
      }
      appinfo.seekg(static_cast<std::streamoff>(after_size), std::ios::cur);
      std::string bytes(size - after_size, '\0');
      if (!appinfo || !appinfo.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
        break;
      }
      if (magic == k_appinfo_v41 && !strings) {
        strings = read_appinfo_strings(appinfo, strings_offset);
        if (!strings) {
          break;
        }
      }
      appinfo_entry_reader_t reader {bytes, magic == k_appinfo_v41 ? &*strings : nullptr};
      if (const auto options = reader.launch_options()) {
        counts[name] = offered_launch_options(*options);
      }
    }
    return counts;
  }

#endif
  std::string steam_launch_choice_note(int options) {
    if (options < 2) {
      return {};
    }
    return "Steam may ask which version of this game to start, because it has several launch options. "
           "If it does, choose one in the stream.";
  }

#ifdef POLARIS_TESTS
  std::map<std::string, int> steam_launch_option_counts(const std::set<std::string> &appids) {
    if (appids.empty()) return {};
    return steam_launch_option_counts(appids, library_home_roots());
  }

  std::map<std::string, int> steam_launch_option_counts(const std::set<std::string> &appids,
                                                     const std::vector<std::filesystem::path> &homes) {
    if (appids.empty()) {
      return {};
    }
    static std::mutex mutex;
    static std::map<std::string, int> cached;
    static std::set<std::string> cached_for;
    static std::filesystem::path cached_path;
    static std::filesystem::file_time_type cached_time {};
    static std::uintmax_t cached_size = 0;

    // The newest appinfo.vdf, when a home holds more than one Steam: the one Steam is writing.
    std::error_code error;
    std::filesystem::path newest;
    std::filesystem::file_time_type newest_time {};
    for (const auto &root : steam_data_roots(homes)) {
      auto path = root / "appcache" / "appinfo.vdf";
      const auto time = std::filesystem::last_write_time(path, error);
      if (!error && (newest.empty() || time > newest_time)) {
        newest = std::move(path);
        newest_time = time;
      }
    }
    if (newest.empty()) {
      return {};
    }
    const auto size = std::filesystem::file_size(newest, error);
    if (error) {
      return {};
    }

    std::lock_guard lock {mutex};
    const bool covered = std::includes(cached_for.begin(), cached_for.end(), appids.begin(), appids.end());
    if (!covered || newest != cached_path || newest_time != cached_time || size != cached_size) {
      std::ifstream in {newest, std::ios::binary};
      // Every title asked for so far, so callers with different lists do not each rescan the file.
      cached_for.insert(appids.begin(), appids.end());
      try {
        cached = in ? parse_steam_launch_option_counts(in, cached_for) : std::map<std::string, int> {};
      } catch (const std::exception &) {
        // Only a note depends on this, so a file it cannot read costs the note and nothing else.
        cached.clear();
      }
      cached_path = newest;
      cached_time = newest_time;
      cached_size = size;
    }
    return cached;
  }

#endif
  steam_input_config_t parse_steam_input_vdf(std::string_view vdf_payload) {
    steam_input_config_t result;
    if (vdf_payload.empty()) {
      return result;
    }

    std::vector<std::string> section;
    std::string pending_section;
    std::set<std::string> forced_apps;
    std::istringstream stream {std::string(vdf_payload)};
    std::string line;
    bool saw_vdf_entry = false;

    const auto quoted = [](const std::string &text, std::size_t from, std::string &out) -> std::size_t {
      const auto open = text.find('"', from);
      if (open == std::string::npos) {
        return std::string::npos;
      }
      const auto close = text.find('"', open + 1);
      if (close == std::string::npos) {
        return std::string::npos;
      }
      out = text.substr(open + 1, close - open - 1);
      return close + 1;
    };

    while (std::getline(stream, line)) {
      const auto begin = line.find_first_not_of(" \t\r");
      if (begin == std::string::npos) {
        continue;
      }
      line = line.substr(begin);
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
      }

      if (line == "{") {
        section.push_back(pending_section);
        pending_section.clear();
        continue;
      }
      if (line == "}") {
        if (!section.empty()) {
          section.pop_back();
        }
        continue;
      }
      if (line.empty() || line.front() != '"') {
        continue;
      }

      std::string key;
      const auto after_key = quoted(line, 0, key);
      if (after_key == std::string::npos) {
        continue;
      }

      std::string value;
      if (quoted(line, after_key, value) == std::string::npos) {
        pending_section = key;
        saw_vdf_entry = true;
        continue;
      }
      saw_vdf_entry = true;

      if (key == "SteamController_XBoxSupport") {
        result.xbox_support_enabled = value == "1";
        continue;
      }

      if (key != "UseSteamControllerConfig" ||
          section.size() < 2 ||
          section[section.size() - 2] != "apps") {
        continue;
      }

      const auto &app_id = section.back();
      if (app_id.empty() || app_id.find_first_not_of("0123456789") != std::string::npos) {
        continue;
      }
      if (value == "2") {
        forced_apps.insert(app_id);
      } else {
        forced_apps.erase(app_id);
      }
    }

    result.parsed = saw_vdf_entry;
    result.forced_app_count = static_cast<int>(forced_apps.size());
    return result;
  }

  steam_input_snapshot_t inspect_steam_input_configs(const std::vector<std::filesystem::path> &paths) {
    steam_input_snapshot_t result;
    for (const auto &path : paths) {
      std::ifstream file(path);
      if (!file.is_open()) {
        continue;
      }

      const std::string payload {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
      const auto profile = parse_steam_input_vdf(payload);
      if (!profile.parsed) {
        continue;
      }
      ++result.profiles_checked;
      if (profile.xbox_support_enabled) {
        ++result.profiles_with_xbox_support;
      }
      result.forced_app_count += profile.forced_app_count;
    }

    if (result.profiles_checked == 0) {
      result.detail = "No readable Steam local profile was found.";
    } else if (result.profiles_with_xbox_support > 0 && result.forced_app_count > 0) {
      result.status = "xbox_opt_in_and_per_app_forced";
      result.detail =
        "Steam Input is opted in for Xbox controllers in " +
        std::to_string(result.profiles_with_xbox_support) +
        " local profile(s), and " +
        std::to_string(result.forced_app_count) +
        " app override(s) force Steam Input on.";
    } else if (result.profiles_with_xbox_support > 0) {
      result.status = "xbox_opt_in";
      result.detail =
        "Steam Input is opted in for Xbox controllers in " +
        std::to_string(result.profiles_with_xbox_support) +
        " local profile(s).";
    } else if (result.forced_app_count > 0) {
      result.status = "per_app_forced";
      result.detail =
        std::to_string(result.forced_app_count) +
        " app override(s) force Steam Input on.";
    } else {
      result.status = "clear";
      result.detail = "Steam Input is not opted in for Xbox controllers, and no app override forces it on.";
    }

    return result;
  }

  steam_input_snapshot_t steam_input_snapshot() {
    static std::mutex guard;
    static steam_input_snapshot_t cached;
    static std::chrono::steady_clock::time_point read_at {};

    const std::lock_guard<std::mutex> lock {guard};
    const auto now = std::chrono::steady_clock::now();
    if (read_at != std::chrono::steady_clock::time_point {} && now - read_at < std::chrono::seconds(30)) {
      return cached;
    }

    cached = inspect_steam_input_configs(
      steam_localconfig_paths(steam_data_roots(library_home_roots()))
    );
    read_at = now;
    return cached;
  }

  std::optional<std::string> set_steam_input_xbox_support(std::string_view vdf_payload, bool enabled) {
    constexpr std::string_view key = "\"SteamController_XBoxSupport\"";
    const auto key_at = vdf_payload.find(key);
    if (key_at == std::string_view::npos) {
      return std::nullopt;
    }

    // The value is the next quoted token, and it has to be on the same line: a
    // key whose value Steam has not written yet must not consume the next
    // setting's value and silently rewrite the wrong field.
    const auto line_end = vdf_payload.find('\n', key_at);
    const auto limit = line_end == std::string_view::npos ? vdf_payload.size() : line_end;
    const auto value_open = vdf_payload.find('"', key_at + key.size());
    if (value_open == std::string_view::npos || value_open >= limit) {
      return std::nullopt;
    }
    const auto value_close = vdf_payload.find('"', value_open + 1);
    if (value_close == std::string_view::npos || value_close >= limit) {
      return std::nullopt;
    }

    const auto current = vdf_payload.substr(value_open + 1, value_close - value_open - 1);
    const std::string_view desired = enabled ? "1" : "0";
    if (current == desired) {
      return std::nullopt;
    }

    std::string updated;
    updated.reserve(vdf_payload.size());
    updated.append(vdf_payload.substr(0, value_open + 1));
    updated.append(desired);
    updated.append(vdf_payload.substr(value_close));
    return updated;
  }

#ifdef POLARIS_TESTS
  playtime_snapshot_t steam_playtime_snapshot() {
    static std::mutex guard;
    static playtime_snapshot_t cached;
    static std::chrono::steady_clock::time_point read_at {};

    const std::lock_guard<std::mutex> lock {guard};
    const auto now = std::chrono::steady_clock::now();
    if (read_at != std::chrono::steady_clock::time_point {} && now - read_at < std::chrono::seconds(30)) {
      return cached;
    }

    std::map<std::string, playtime_t> fresh;
    for (const auto &path : steam_localconfig_paths(steam_data_roots(library_home_roots()))) {
      std::ifstream file(path);
      if (!file.is_open()) {
        continue;
      }
      const std::string payload {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
      for (auto &[app_id, played] : parse_steam_playtime_vdf(payload)) {
        // One machine can hold several Steam accounts; the one that played most is the
        // one whose number means anything to whoever is looking at the library.
        auto &slot = fresh[app_id];
        if (played.minutes > slot.minutes) {
          slot = played;
        }
      }
    }

    cached.by_app_id = std::move(fresh);
    cached.read_at = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch()
    )
                       .count();
    read_at = now;
    return cached;
  }

  std::map<std::string, playtime_t> parse_steam_playtime_vdf(std::string_view vdf_payload) {
    std::map<std::string, playtime_t> playtime;
    if (vdf_payload.empty()) {
      return playtime;
    }

    // The block a key sits in is what makes it meaningful here: localconfig.vdf holds a
    // whole user profile, and "apps" is only one branch of it.
    std::vector<std::string> section;
    std::string pending_section;
    std::istringstream stream {std::string(vdf_payload)};
    std::string line;

    const auto quoted = [](const std::string &text, std::size_t from, std::string &out) -> std::size_t {
      const auto open = text.find('"', from);
      if (open == std::string::npos) {
        return std::string::npos;
      }
      const auto close = text.find('"', open + 1);
      if (close == std::string::npos) {
        return std::string::npos;
      }
      out = text.substr(open + 1, close - open - 1);
      return close + 1;
    };

    while (std::getline(stream, line)) {
      const auto begin = line.find_first_not_of(" \t\r");
      if (begin == std::string::npos) {
        continue;
      }
      line = line.substr(begin);
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
      }

      if (line == "{") {
        section.push_back(pending_section);
        pending_section.clear();
        continue;
      }
      if (line == "}") {
        if (!section.empty()) {
          section.pop_back();
        }
        continue;
      }
      if (line.empty() || line[0] != '"') {
        continue;
      }

      std::string key;
      const auto after_key = quoted(line, 0, key);
      if (after_key == std::string::npos) {
        continue;
      }

      std::string value;
      if (quoted(line, after_key, value) == std::string::npos) {
        // A bare quoted token opens the block named on the next line.
        pending_section = key;
        continue;
      }

      // Inside "apps" the enclosing section is the app id itself.
      if (section.size() < 2 || section.back().empty()) {
        continue;
      }
      const auto &owner = section[section.size() - 2];
      if (owner != "apps") {
        continue;
      }
      const auto &app_id = section.back();
      if (app_id.find_first_not_of("0123456789") != std::string::npos) {
        continue;
      }

      try {
        if (key == "Playtime") {
          playtime[app_id].minutes = std::stoll(value);
        } else if (key == "LastPlayed") {
          playtime[app_id].last_played = std::stoll(value);
        }
      } catch (...) {
        // A field Steam wrote in a shape we do not understand is not a reason to lose
        // every other game's playtime.
        continue;
      }
    }

    // An entry that only ever recorded a launch, never a minute, says nothing worth
    // showing, so it does not travel.
    for (auto it = playtime.begin(); it != playtime.end();) {
      it = it->second.minutes > 0 ? std::next(it) : playtime.erase(it);
    }
    return playtime;
  }

#endif
  std::vector<std::filesystem::path> steam_localconfig_paths(const std::vector<std::filesystem::path> &roots) {
    std::vector<std::filesystem::path> found;
    // A stock Linux install symlinks ~/.steam/steam at ~/.local/share/Steam, and both
    // are probed as roots, so the same profile arrives twice. Callers that merge by
    // app id never noticed; callers that count -- Doctor reports "N app override(s)"
    // -- reported double. Identity is the resolved file, not the path used to reach it.
    std::set<std::filesystem::path> seen;
    for (const auto &root : roots) {
      // A fresh code per query: one shared across the walk stays set after the first
      // user directory that has no localconfig, and silently swallows every later one.
      std::error_code root_ec;
      const auto userdata = root / "userdata";
      if (!std::filesystem::is_directory(userdata, root_ec) || root_ec) {
        continue;
      }

      std::error_code walk_ec;
      std::filesystem::directory_iterator users(userdata, walk_ec);
      if (walk_ec) {
        continue;
      }

      for (const auto &user : users) {
        std::error_code entry_ec;
        if (!user.is_directory(entry_ec) || entry_ec) {
          continue;
        }
        auto candidate = user.path() / "config" / "localconfig.vdf";
        std::error_code file_ec;
        if (std::filesystem::is_regular_file(candidate, file_ec) && !file_ec) {
          // Deduplicate on the resolved target, but report the path we walked: the
          // raw path is what a caller can act on, and a file we cannot resolve is
          // still worth reading once.
          std::error_code canonical_ec;
          auto identity = std::filesystem::weakly_canonical(candidate, canonical_ec);
          if (canonical_ec) {
            identity = candidate;
          }
          if (!seen.insert(std::move(identity)).second) {
            continue;
          }
          found.push_back(std::move(candidate));
        }
      }
    }
    return found;
  }

#ifdef POLARIS_TESTS
  std::vector<lutris_game_t> parse_lutris_list_games_json(std::string_view json_payload) {
    std::vector<lutris_game_t> games;
    if (json_payload.empty()) {
      return games;
    }

    try {
      const auto payload = nlohmann::json::parse(json_payload);
      if (!payload.is_array()) {
        return games;
      }

      for (const auto &entry : payload) {
        if (!entry.is_object()) {
          continue;
        }

        const auto name = entry.value("name", "");
        const auto slug = trim_copy(entry.value("slug", ""));
        if (name.empty() || !is_lutris_slug_safe(slug)) {
          continue;
        }

        games.push_back(lutris_game_t {
          .name = name,
          .slug = slug,
          .runner = entry.value("runner", ""),
          .command = lutris_launch_command(slug),
          .image_path = entry.contains("coverPath") && entry["coverPath"].is_string() ?
            supported_image_path_or_empty(entry["coverPath"].get<std::string>()) :
            "",
          .playtime_seconds = entry.contains("playtimeSeconds") && entry["playtimeSeconds"].is_number() ?
            static_cast<int64_t>(entry["playtimeSeconds"].get<double>()) :
            0,
        });
      }
    } catch (...) {
      games.clear();
    }

    return games;
  }

  std::optional<lutris_game_t> parse_lutris_game_config(const std::filesystem::path &path) {
    std::ifstream file(path);
    if (!file) {
      return std::nullopt;
    }

    std::string name;
    std::string slug;
    std::string game_slug;
    std::string runner;

    std::string line;
    while (std::getline(file, line)) {
      const auto scalar = parse_top_level_yaml_scalar(line);
      if (!scalar) {
        continue;
      }

      const auto &[key, value] = *scalar;
      if (key == "name") {
        name = value;
      } else if (key == "slug") {
        slug = value;
      } else if (key == "game_slug") {
        game_slug = value;
      } else if (key == "runner") {
        runner = value;
      }
    }

    if (slug.empty()) {
      slug = game_slug;
    }
    if (slug.empty()) {
      slug = path.stem().string();
    }
    slug = trim_copy(slug);

    if (!is_lutris_slug_safe(slug)) {
      return std::nullopt;
    }

    if (name.empty()) {
      name = slug_to_name(slug);
    }

    // Where the config was found is what says how to launch it: a config under
    // ~/.var/app/net.lutris.Lutris belongs to a Flatpak install that has no lutris on PATH.
    const auto install = path_is_under_flatpak_app(path, lutris_flatpak_app_id) ?
      launcher_install_t::flatpak :
      launcher_install_t::native;

    return lutris_game_t {
      .name = name,
      .slug = slug,
      .runner = runner,
      .command = lutris_launch_command(slug, install),
    };
  }

  std::vector<lutris_game_t> scan_lutris_games(const std::filesystem::path &games_dir) {
    return scan_lutris_games(std::vector<std::filesystem::path> {games_dir});
  }

  std::vector<lutris_game_t> scan_lutris_games(const std::vector<std::filesystem::path> &games_dirs) {
    std::vector<lutris_game_t> games;
    std::vector<std::filesystem::path> config_paths;
    std::set<std::filesystem::path> lutris_roots;
    for (const auto &games_dir : games_dirs) {
      std::error_code ec;
      if (!std::filesystem::is_directory(games_dir, ec)) {
        continue;
      }

      lutris_roots.insert(games_dir.parent_path());

      for (const auto &entry : std::filesystem::directory_iterator(games_dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec) {
          break;
        }

        std::error_code entry_ec;
        if (!entry.is_regular_file(entry_ec)) {
          continue;
        }

        const auto extension = entry.path().extension().string();
        if (extension == ".yml" || extension == ".yaml") {
          config_paths.push_back(entry.path());
        }
      }
    }

    std::sort(config_paths.begin(), config_paths.end());

    std::set<std::string> seen_slugs;
    for (const auto &path : config_paths) {
      auto game = parse_lutris_game_config(path);
      if (!game) {
        continue;
      }

      if (!seen_slugs.insert(game->slug).second) {
        continue;
      }

      if (game->image_path.empty()) {
        std::vector<std::filesystem::path> roots(lutris_roots.begin(), lutris_roots.end());
        game->image_path = find_lutris_image_path(
          game->slug,
          roots
        );
      }

      games.push_back(std::move(*game));
    }

    return games;
  }

  std::vector<lutris_game_t> scan_lutris_library(const std::vector<std::filesystem::path> &games_dirs) {
    std::vector<lutris_game_t> games;
    std::set<std::string> seen_slugs;

    append_unique_lutris_games(games, seen_slugs, parse_lutris_list_games_json(read_lutris_list_games_json()));
    if (!games.empty()) {
      return games;
    }

    append_unique_lutris_games(games, seen_slugs, scan_lutris_games(games_dirs));

    return games;
  }

#endif
}  // namespace game_library
