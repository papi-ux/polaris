/**
 * @file src/game_library_scanner.h
 * @brief Helpers for discovering third-party launcher libraries.
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace game_library {

  /**
   * @brief Which packaging of a launcher a library entry was discovered through.
   *
   * The launch command has to follow the install that produced the entry: a Flatpak-only
   * host has no `heroic` or `lutris` on PATH, and a native host should keep the command it
   * already has.
   */
  enum class launcher_install_t {
    native,
    flatpak,
  };

  struct lutris_game_t {
    std::string name;
    std::string slug;
    std::string runner;
    std::string command;
    std::string image_path;
    int64_t playtime_seconds = 0;  // as Lutris reports it; 0 when it does not
  };

  /**
   * @brief How long a launcher says one of its games has been played.
   *
   * Minutes rather than seconds because that is the coarser of the two units the
   * launchers use, and rounding up to it loses nothing anyone reads.
   */
  struct playtime_t {
    int64_t minutes = 0;      // total, as the owning launcher counts it
    int64_t last_played = 0;  // unix seconds; 0 when the launcher does not say
  };

  std::map<std::string, std::string> read_steam_manifest(const std::filesystem::path &path);
  bool is_lutris_slug_safe(const std::string &slug);
  std::vector<std::filesystem::path> library_home_roots(std::string_view runtime_home, std::string_view account_home,
                                                        const std::filesystem::path &home_link_target = {});
  std::vector<std::filesystem::path> library_home_roots();
  std::string find_lutris_image_path(const std::string &slug, const std::vector<std::filesystem::path> &lutris_roots);
  std::string lutris_launch_command(const std::string &slug);
  std::string lutris_launch_command(const std::string &slug, launcher_install_t install);
  std::vector<lutris_game_t> parse_lutris_list_games_json(std::string_view json_payload);
  std::optional<lutris_game_t> parse_lutris_game_config(const std::filesystem::path &path);
  std::vector<lutris_game_t> scan_lutris_games(const std::filesystem::path &games_dir);
  std::vector<lutris_game_t> scan_lutris_games(const std::vector<std::filesystem::path> &games_dirs);
  std::vector<lutris_game_t> scan_lutris_library(const std::vector<std::filesystem::path> &games_dirs);

  /** @brief Where Lutris keeps its per-game YAML, for each install we can see. */
  std::vector<std::filesystem::path> lutris_game_config_dirs(const std::vector<std::filesystem::path> &home_roots);

  /** @brief Where Lutris keeps its artwork, for each install we can see. */
  std::vector<std::filesystem::path> lutris_art_roots(const std::vector<std::filesystem::path> &home_roots);

  /**
   * @brief True when the path lives inside a Flatpak application's per-app home.
   *
   * Flatpak maps `XDG_CONFIG_HOME` and friends into `~/.var/app/<app-id>/`, so where a
   * library file was found is what tells us how to launch it.
   */
  bool path_is_under_flatpak_app(const std::filesystem::path &path, std::string_view app_id);

  /** @brief One Heroic library file, and the install it belongs to. */
  struct heroic_library_file_t {
    std::filesystem::path path;
    std::string store;  // Polaris-facing store name: gog or epic
    launcher_install_t install = launcher_install_t::native;
  };

  /** @brief One validated, launchable Heroic library entry. */
  struct heroic_game_t {
    std::string name;
    std::string app_name;
    std::string store;
    std::string runner;
    launcher_install_t install = launcher_install_t::native;
    std::string command;
    std::string poster_url;
    std::string hero_url;
    /// Normalised platform the title installs as: "windows", "linux", or empty when unknown.
    std::string platform;
    /// How it will actually run: "proton", "wine", "native", or empty when unknown.
    std::string runtime;
    /// The runtime's own label, e.g. "Proton-GE Latest". Empty for native titles.
    std::string runtime_name;
  };

  /// A title's platform and the runtime that will execute it.
  struct heroic_runtime_t {
    std::string platform;
    std::string runtime;
    std::string runtime_name;
  };

  /**
   * @brief Normalise the platform Heroic records for an installed title.
   * @param platform Heroic's own value, e.g. "Windows", "Linux", "Mac".
   * @param linux_native Heroic's is_linux_native flag.
   *
   * Heroic writes the installed platform in mixed case and only sometimes, so a
   * title with no recorded platform falls back to the native flag rather than
   * guessing Windows.
   */
  std::string normalize_heroic_platform(std::string_view platform, bool linux_native);

  /**
   * @brief Decide what a title will run under from its per-game Heroic config.
   * @param wine_type Heroic's wineVersion.type, e.g. "proton" or "wine".
   * @param wine_name Heroic's wineVersion.name, e.g. "Proton-GE Latest".
   * @param platform Normalised platform from normalize_heroic_platform().
   *
   * A Linux-native title runs natively whatever a stale wine entry says, and a
   * Windows title with no usable runtime reports none rather than inventing one.
   */
  heroic_runtime_t heroic_runtime_from_config(std::string_view wine_type, std::string_view wine_name, std::string_view platform);

  /**
   * @brief Find the Heroic config root that owns a library file.
   * @param library_path A Heroic library file, at whatever depth it sits.
   *
   * Heroic's library files live at different depths under the same root:
   * `store_cache/legendary_library.json` is one level down while
   * `legendaryConfig/legendary/installed.json` is two. Walking up to the
   * directory that actually holds `GamesConfig` avoids assuming either.
   */
  std::filesystem::path heroic_config_root_for_library(const std::filesystem::path &library_path);

  /**
   * @brief Read the runtime Heroic recorded for one title.
   * @param config_root A Heroic config directory, e.g. ~/.config/heroic.
   *
   * Heroic keeps the wine or proton choice per game rather than in the library
   * file, so the platform alone cannot say what will actually run.
   */
  heroic_runtime_t heroic_runtime_for_app(const std::filesystem::path &config_root, const std::string &app_name, const std::string &platform);

  /** @brief The stable API/storage name for a launcher installation. */
  std::string heroic_install_name(launcher_install_t install);

  /** @brief Parse a stable API/storage installation name. */
  std::optional<launcher_install_t> heroic_install_from_name(std::string_view install);

  /** @brief Map a Polaris-facing Heroic store to Heroic's protocol runner. */
  std::string heroic_runner_for_store(std::string_view store);

  /** @brief Validate scanner/import metadata and derive its command without trusting the browser. */
  std::optional<heroic_game_t> heroic_game_from_metadata(
    const std::string &app_name,
    const std::string &store,
    const std::string &runner,
    std::string_view install
  );

  /** @brief Heroic's installed-games manifests, native install first. */
  std::vector<heroic_library_file_t> heroic_installed_files(const std::vector<std::filesystem::path> &home_roots);

  /** @brief Heroic's cached store libraries, used to recover installed-game metadata. */
  std::vector<heroic_library_file_t> heroic_cache_files(const std::vector<std::filesystem::path> &home_roots);

  /** @brief True when a Heroic app name is safe to place in a launch command. */
  bool is_heroic_app_name_safe(const std::string &app_name);

  /**
   * @brief The command that opens Heroic itself, with no game attached.
   * @param install Which packaging of Heroic the library entries came from.
   *
   * Unlike a game launch this keeps Heroic's window: the entry exists so a player
   * can reach the launcher from the stream, install something, or fix a login.
   */
  std::string heroic_launcher_command(launcher_install_t install);

  /** @brief The `heroic://launch` command for one title, for the install that has it. */
  std::string heroic_launch_command(const std::string &store, const std::string &app_name, launcher_install_t install);

  /** @brief Current and exact older Polaris launch forms for one Heroic installation. */
  std::vector<std::string> heroic_launch_commands_for_install(
    const std::string &store,
    const std::string &app_name,
    launcher_install_t install
  );

  /** @brief Every command form that could launch one Heroic title, for import dedup. */
  std::vector<std::string> heroic_launch_commands(const std::string &store, const std::string &app_name);

  /** @brief Parse only the exact Heroic command form emitted by older Polaris releases. */
  std::optional<heroic_game_t> parse_legacy_heroic_launch_command(std::string_view command);

  /** @brief Parse Legendary's installed-games manifest into validated launchable entries. */
  std::vector<heroic_game_t> parse_heroic_installed_json(
    std::string_view json_payload,
    const std::string &store,
    launcher_install_t install
  );

  /** @brief Join GOG's installed identities to its cached game metadata. */
  std::vector<heroic_game_t> parse_heroic_gog_library_json(
    std::string_view installed_json_payload,
    std::string_view library_json_payload,
    launcher_install_t install
  );

  /** @brief Parse installed Legendary, Nile, or sideload cache entries into validated launchable entries. */
  std::vector<heroic_game_t> parse_heroic_cache_json(
    std::string_view json_payload,
    const std::string &store,
    launcher_install_t install
  );

  /** @brief Resolve one exact installed Epic, Amazon, or sideload title from Heroic's local cache. */
  std::optional<heroic_game_t> find_heroic_cached_game(
    const std::vector<std::filesystem::path> &home_roots,
    const std::string &app_name,
    const std::string &store,
    launcher_install_t install
  );

  // The same app id can belong to two stores or two Heroic installations.
  using heroic_runtime_snapshot_t = std::map<
    std::tuple<launcher_install_t, std::string, std::string>, heroic_runtime_t>;

  using heroic_sources_t = std::set<std::pair<std::string, launcher_install_t>>;
  const heroic_sources_t &all_heroic_sources();
  std::vector<heroic_game_t> scan_heroic_games(const std::vector<std::filesystem::path> &homes,
                                               const heroic_sources_t &sources);

  /** @brief Read installed games and their current runtime settings from explicit home roots. */
  heroic_runtime_snapshot_t read_heroic_runtime_snapshot(const std::vector<std::filesystem::path> &home_roots,
                                                       const heroic_sources_t &sources = all_heroic_sources());

  /** @brief Current Heroic runtime metadata, cached for 30 seconds like Steam playtime. */
  heroic_runtime_snapshot_t heroic_runtime_snapshot(const heroic_sources_t &sources = all_heroic_sources());

  /**
   * @brief Steam app id to playtime, read from one localconfig.vdf payload.
   *
   * Keyed by app id as a string, because that is how Steam writes it and how the app
   * catalogue already carries it.
   */
  std::map<std::string, playtime_t> parse_steam_playtime_vdf(std::string_view vdf_payload);

  /** @brief Every localconfig.vdf belonging to a Steam user under the given roots. */
  std::vector<std::filesystem::path> steam_localconfig_paths(const std::vector<std::filesystem::path> &roots);

  /**
   * @brief How many launch options Steam may offer for each title, read from one appinfo.vdf.
   *
   * Only the titles asked for are parsed; every other entry is skipped by its size. An option that
   * needs a beta branch or a DLC is not counted, because owning either cannot be read here, and
   * neither is one for 32-bit systems. The count is the largest of the Windows and Linux sets, with
   * and without Steam Deck's options, since which applies is Steam's call. So it says only that
   * Steam may ask: a choice the player told Steam to remember is not read either. A file or entry
   * that cannot be understood reports nothing.
   */
  std::map<std::string, int> parse_steam_launch_option_counts(std::istream &appinfo, const std::set<std::string> &appids);

  /**
   * @brief Launch option counts from this host's Steam, cached until appinfo.vdf changes.
   *
   * Read only: Steam's own files and settings are never written.
   */
  std::map<std::string, int> steam_launch_option_counts(const std::set<std::string> &appids);
  std::map<std::string, int> steam_launch_option_counts(const std::set<std::string> &appids,
                                                     const std::vector<std::filesystem::path> &homes);

  /**
   * @brief What to tell a player about a title with this many launch options.
   * @return The sentence, or an empty string when Steam has nothing to ask.
   */
  std::string steam_launch_choice_note(int options);

  /** @brief Where Steam keeps its data, for each home directory we know about. */
  std::vector<std::filesystem::path> steam_data_roots(const std::vector<std::filesystem::path> &home_roots);

  /**
   * @brief Steam Input settings relevant to Polaris' emulated Xbox controller.
   *
   * App ids and profile paths deliberately do not leave the parser. Doctor only
   * needs the aggregate conflict state, and diagnostics exports must not reveal
   * which local account owns a profile or which games are installed.
   */
  struct steam_input_config_t {
    bool parsed = false;
    bool xbox_support_enabled = false;
    int forced_app_count = 0;
  };

  /** @brief Read the relevant settings from one localconfig.vdf payload. */
  steam_input_config_t parse_steam_input_vdf(std::string_view vdf_payload);

  /**
   * @brief PII-free aggregate of the Steam profiles Polaris could inspect.
   */
  struct steam_input_snapshot_t {
    std::string status = "unknown";
    int profiles_checked = 0;
    int profiles_with_xbox_support = 0;
    int forced_app_count = 0;
    std::string detail;

    bool conflict() const {
      return profiles_with_xbox_support > 0 || forced_app_count > 0;
    }
  };

  /** @brief Inspect an explicit set of profile files without caching. */
  steam_input_snapshot_t inspect_steam_input_configs(const std::vector<std::filesystem::path> &paths);

  /** @brief Inspect locally discovered Steam profiles, cached briefly. */
  steam_input_snapshot_t steam_input_snapshot();

  /**
   * @brief Rewrite one profile's host-wide Xbox Steam Input opt-in.
   *
   * Returns the whole updated payload, or nullopt when the key is absent or
   * already holds the requested value, so a caller can skip the write entirely.
   * Everything outside that one value is preserved byte for byte: this edits a
   * live Steam profile, and a reformatting writer would be a far worse bug than
   * the setting it came to change.
   */
  std::optional<std::string> set_steam_input_xbox_support(std::string_view vdf_payload, bool enabled);

  /** @brief What the launcher files said, and when we last looked. */
  struct playtime_snapshot_t {
    std::map<std::string, playtime_t> by_app_id;
    int64_t read_at = 0;  // unix seconds; localconfig.vdf lags Steam cloud, so this is worth saying
  };

  /**
   * @brief Steam playtime for every locally known game, cached briefly.
   *
   * A library listing serialises every game in one pass, so this is read once for the
   * request rather than once per game. Playtime that is half a minute stale is still true.
   */
  playtime_snapshot_t steam_playtime_snapshot();

}  // namespace game_library
