// Declarative library add-ons. The only operations available to a package are the
// host capabilities below. Manifest fields never name a program, path or URL.
#pragma once

#include "library_catalog_artwork_activity.h"

#include "library_catalog_files.h"
#include "library_catalog_contract.h"
#include "library_catalog_repository_url.h"
#include "game_artwork.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace library_catalog {
  namespace fs = std::filesystem;
  using json = nlohmann::json;
  inline constexpr size_t max_package = 768 * 1024;
  inline constexpr size_t max_request = 2 * max_package;
  inline constexpr size_t max_state = 12 * 1024 * 1024;
  inline constexpr int host_api = 15;
  struct heroic_store_files {
    const char *store;
    const char *installed;
    const char *library;
    const char *list;
  };
  inline constexpr heroic_store_files heroic_inputs[] = {
    {"epic", "legendaryConfig/legendary/installed.json", "store_cache/legendary_library.json", "library"},
    {"gog", "gog_store/installed.json", "store_cache/gog_library.json", "games"},
    {"amazon", nullptr, "store_cache/nile_library.json", "library"},
    {"sideload", nullptr, "sideload_apps/library.json", "games"}
  };
  inline bool compatible_api(const json &api, const json &kind, const json &id) {
#ifdef __linux__
    if (api == 15) return kind == "source" && id == "steam";
    if (api == 14) return kind == "source" && (id == "steam" || id == "lutris");
    if (api == 9 && kind == "source") {
      if (id == "rom-folders") return true;
#ifdef POLARIS_BUILD_GIO
      if (id == "linux-game-shortcuts") return true;
#endif
    }
#ifdef POLARIS_BUILD_GIO
    if (api == 12) return kind == "artwork" && id == "launchbox-library";
#endif
    if (api == 8) return kind == "tool" && id == "mangohud";
    if (api == 11) return kind == "tool" && id == "game-save-backups";
    if (api == 6) return kind == "source" && (id == "eden" || id == "lutris");
    if (api == 5) return kind == "source" && id == "heroic-epic";
    if (api == 4) return kind == "source" && id == "steam";
#endif
    if (api == 13) return kind == "artwork" && (id == "steamgriddb" || id == "libretro-artwork");
    if (api == 10) return kind == "artwork" && id == "libretro-artwork";
    if (api == 7) return kind == "artwork" && (id == "es-de-library" || id == "wikimedia");
    return api == 1 || (api == 2 && kind == "source") || (api == 3 && kind == "artwork");
  }
  // Exact reviewed first-party artifact bytes. A new digest needs independent
  // admission here before the host will identify it as reviewed.
  inline const std::map<std::string, std::string> reviewed {
    {"heroic-epic", "f10f1095f1c073faeb9cd7cb8d3f008a3fce3e2a2f7d80db066fda1b232d55b0"},
    {"launcher-icons", "7645cc4f3e1ecedb1931043e2ac566fc29ee1421f7803ef0ee992f992969361e"},
    {"library-summary", "9bb91776af707b8e472035a34061fd68b974f9d9e55502128e3af168e39f9971"}
  };

  // Local packages offered by the current host installation.
  inline const std::map<std::string, std::string> included_pins {
    {"library-summary", "9fc3d09edcde8aaa953f61349a3ba2af32c0a747eeb1d16b547610469df7a3ca"}
  };

  inline bool reviewed_launcher_pack(const std::string &id, const std::string &sha) {
    // Older Libraries can already contain these reviewed bytes in their saved sidecar.
    return id == "launcher-icons" && (sha == "7650b65d168e7dc59585736278971f3abc5273e375f778b307f196c0c24ddb2c" ||
      sha == "9720f130e9dbe56653085cb2cc18df899e0bb3089cfe41accf2fe229931e7fe7");
  }

  inline void require(bool ok, const char *reason) {
    if (!ok) throw std::invalid_argument(reason);
  }

  inline std::string hex(const unsigned char *bytes, size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < count; ++i) {
      out.push_back(digits[bytes[i] >> 4]);
      out.push_back(digits[bytes[i] & 15]);
    }
    return out;
  }

  inline std::string digest(std::string_view raw) {
    unsigned char bytes[EVP_MAX_MD_SIZE];
    unsigned count = 0;
    require(EVP_Digest(raw.data(), raw.size(), bytes, &count, EVP_sha256(), nullptr) == 1, "Cannot hash package");
    return hex(bytes, count);
  }

  inline std::string decode64(const std::string &encoded, size_t limit) {
    require(!encoded.empty() && encoded.size() % 4 == 0 && encoded.size() <= 4 * ((limit + 2) / 3),
            "Invalid or oversized base64 data");
    const auto padding = encoded.ends_with("==") ? 2 : encoded.ends_with("=") ? 1 : 0;
    require(encoded.find('=') >= encoded.size() - padding, "Invalid base64 padding");
    std::string bytes(encoded.size() / 4 * 3, '\0');
    const int size = EVP_DecodeBlock(reinterpret_cast<unsigned char *>(bytes.data()),
      reinterpret_cast<const unsigned char *>(encoded.data()), static_cast<int>(encoded.size()));
    require(size >= padding && static_cast<size_t>(size - padding) <= limit, "Invalid base64 data");
    bytes.resize(size - padding);
    return bytes;
  }

  inline std::string read_bytes(const fs::path &path, size_t limit) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    require(in.good(), "Could not open catalog file");
    const auto size = in.tellg();
    require(size >= 0 && static_cast<size_t>(size) <= limit, "Invalid catalog file size");
    std::string bytes(static_cast<size_t>(size), '\0');
    in.seekg(0);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    require(in.good() && in.peek() == std::char_traits<char>::eof(), "Catalog file changed during read");
    return bytes;
  }

  inline json parse(std::string_view raw) {
    // Reject ambiguous objects and deeply nested inputs before constructing a DOM.
    std::vector<std::set<std::string>> keys;
    return json::parse(raw, [&](int depth, json::parse_event_t event, json &value) {
      require(depth < 24, "Catalog data is nested too deeply");
      if (event == json::parse_event_t::object_start) keys.emplace_back();
      if (event == json::parse_event_t::key) require(keys.back().insert(value.get<std::string>()).second, "Duplicate catalog field");
      if (event == json::parse_event_t::object_end) keys.pop_back();
      return true;
    });
  }

  inline void only_keys(const json &obj, std::initializer_list<std::string_view> keys) {
    require(obj.is_object(), "Expected an object in package");
    for (const auto &[key, value] : obj.items())
      require(std::find(keys.begin(), keys.end(), key) != keys.end(), "Unsupported package field");
  }

  inline std::string label(const json &value, size_t limit = 120) {
    const auto text = value.get<std::string>();
    require(!text.empty() && text.size() <= limit &&
      std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; }), "Invalid package text");
    return text;
  }

  inline std::string field_text(const json &row, const char *name) {
    const auto i = row.find(name);
    return i != row.end() && i->is_string() ? i->get<std::string>() : std::string {};
  }

  inline json saved_metadata(const json &app) {
    json result = json::object();
    for (const auto field : {"platform","region","players","tags","genres","description","developer","publisher"}) {
      const auto i = app.find(std::string_view(field) == "genres" ? "genres" : std::string("catalog-") + field);
      if (i == app.end()) continue;
      if (std::string_view(field) == "tags" || std::string_view(field) == "genres") {
        if (i->is_array()) for (const auto &value : *i) {
          if (value.is_string() && !value.get_ref<const std::string &>().empty()) result[field].push_back(value);
        }
      } else if (i->is_string() && !i->get_ref<const std::string &>().empty()) {
        result[field] = *i;
      }
    }
    return result;
  }

  inline bool source_named(std::string_view source, std::string_view expected) {
    return source.size() == expected.size() && std::equal(source.begin(),source.end(),expected.begin(),
      [](char c,char lower) { return c == lower || c == lower - ('a' - 'A'); });
  }

  inline bool heroic_source(std::string_view source) { return source_named(source,"heroic"); }

  inline bool valid_digest(std::string_view digest) {
    return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == digest.npos;
  }

  inline bool valid_id(std::string_view id) {
    return !id.empty() && id.front() != '-' && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
  }

  inline std::array<unsigned, 3> version_numbers(std::string_view version) {
    std::array<unsigned, 3> numbers {};
    for (size_t i = 0; i < numbers.size(); ++i) {
      const auto end = version.find('.');
      const auto part = version.substr(0, end);
      require(!part.empty() && part.size() <= 6 && (part.size() == 1 || part.front() != '0') &&
              ((i == 2) == (end == version.npos)), "Use a three-part numeric version");
      const auto last = part.data() + part.size();
      const auto parsed = std::from_chars(part.data(), last, numbers[i]);
      require(parsed.ec == std::errc {} && parsed.ptr == last, "Invalid package version");
      if (i != 2) version.remove_prefix(end + 1);
    }
    return numbers;
  }

  struct image_record {
    std::string title, credit;
    std::map<std::string, std::string> images;  // packaged PNG payloads, never URLs
    json metadata = json::object();
  };
  enum class write_target { catalog_state, saved_library, initial_catalog };

  // A directory rename alone can replace a read-only file. Editing the player's existing
  // Library also requires write access to the file itself and must preserve its ownership.
  inline void replace_saved_library(const fs::path &temp, const fs::path &path) {
#ifdef _WIN32
    if (!std::fstream(path, std::ios::binary | std::ios::in | std::ios::out))
      throw std::runtime_error("The saved Library is read-only or cannot be opened for writing.");
    if (!::ReplaceFileW(path.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr))
      throw std::system_error(::GetLastError(), std::system_category(), "Cannot replace the saved Library");
#else
    catalog_fd target {::open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    struct stat original {}, staged {};
    require(target.fd >= 0 && ::fstat(target.fd, &original) == 0 && S_ISREG(original.st_mode) &&
            (original.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) != 0,
            "The saved Library is read-only or cannot be opened for writing.");
    if (::stat(temp.c_str(), &staged) != 0) throw std::system_error(errno, std::generic_category(), "Cannot inspect staged Library");
    if (original.st_uid != staged.st_uid || original.st_gid != staged.st_gid) {
      if (::chown(temp.c_str(), original.st_uid, original.st_gid) != 0)
        throw std::system_error(errno, std::generic_category(), "Cannot preserve the saved Library's owner and group");
    }
    fs::permissions(temp, static_cast<fs::perms>(original.st_mode) & fs::perms::mask);
    fs::rename(temp, path);
#endif
  }

  inline void atomic_write(const fs::path &path, const std::string &bytes, write_target target = write_target::catalog_state) {
    // Stage one complete generation on the same filesystem. An interruption
    // before rename leaves the prior generation and every library entry intact.
    // Only the player-configured Library may resolve a link. Stage beside its real file
    // so the atomic replacement stays on that volume and leaves the configured link intact.
    const auto destination = target == write_target::saved_library ? fs::canonical(path) : path;
    unsigned char token[16];
    require(RAND_bytes(token, sizeof(token)) == 1, "Could not stage catalog state");
    const auto staging = fs::path(destination.string() + ".stage-" + hex(token, sizeof(token)));
    require(fs::create_directory(staging), "Cannot create catalog staging directory");
    try {
      fs::permissions(staging, fs::perms::owner_all);
      const auto temp = staging / "state.json";
      std::ofstream out(temp, std::ios::binary);
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      out.close();
      require(out.good(), "Could not save catalog state");
      fs::permissions(temp, fs::perms::owner_read | fs::perms::owner_write);
      if (fs::exists(destination)) {
        require(fs::is_regular_file(fs::symlink_status(destination)), "Catalog destination must be a regular file");
        if (target == write_target::catalog_state) fs::permissions(temp, fs::status(destination).permissions());
      }
      if (target == write_target::saved_library) {
        require(fs::canonical(path) == destination, "The configured Library changed during the save");
        replace_saved_library(temp, destination);
      } else if (target == write_target::initial_catalog) {
        // Publish both starters in one generation, never overwriting another process's decision.
        fs::create_hard_link(temp, destination);
        fs::remove(temp);
      } else {
        fs::rename(temp, path);
      }
    } catch (...) {
      std::error_code ignored;
      fs::remove_all(staging, ignored);
      throw;
    }
    std::error_code ignored;
    fs::remove(staging,ignored);
  }

  inline bool tool_text(const json &value, size_t limit) {
    if (!value.is_string()) return false;
    const auto &text = value.get_ref<const std::string &>();
    return !text.empty() && text.size() <= limit &&
      std::none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32 || c == 127; });
  }

  // A tool's saved decisions. Game Save Backups keeps the one folder the player chose, how many
  // backups to keep, and the exact Ludusavi title the player confirmed for each saved game.
  inline bool valid_tool_state(std::string_view tool, const json &state) {
    if (tool != "ludusavi-save-backups" || !state.is_object() || state.size() > 3) return false;
    for (const auto &[key, value] : state.items()) {
      if (key == "destination") {
        if (!tool_text(value, 1024) || value.get_ref<const std::string &>().front() != '/') return false;
      } else if (key == "keep") {
        if (!value.is_number_integer() || value.get<int>() < 1 || value.get<int>() > 20) return false;
      } else if (key == "titles") {
        if (!value.is_object() || value.size() > 4096) return false;
        for (const auto &[uuid, title] : value.items())
          if (!game_artwork::is_valid_uuid(uuid) || !tool_text(title, 256)) return false;
      } else {
        return false;
      }
    }
    return true;
  }

  inline bool valid_steam_account(const std::string &id) {
    if (id.empty() || id.front() == '0' || id.size() > 10) return false;
    uint32_t value = 0;
    const auto result = std::from_chars(id.data(),id.data()+id.size(),value);
    return result.ec == std::errc{} && result.ptr == id.data()+id.size();
  }

  struct steam_art_account {
    std::string installation, number, binding;
  };

  struct package {
    json info;
    std::string raw, pin;
    std::map<std::string, image_record> records;
    std::set<std::string> installations;
    std::set<std::string, std::less<>> stores;
    std::string store, group_by, repository_index;
    json recipe;
    // Private host decisions. Store checked identities, never filesystem paths.
    std::map<std::string,std::string> steam_folders;
    std::optional<steam_art_account> steam_account;
    std::set<std::string> overlay_games;
    json rom_folders = json::object();
    // A tool's own saved decisions, validated by its tool kind (see valid_tool_state).
    json tool_state;
    bool enabled = true, granted = false;

    bool lutris_database() const { return store == "lutris" && (info.at("api") == 6 || info.at("api") == 14); }

    bool supplies(std::string_view requested) const {
      return stores.empty() ? !store.empty() && store == requested : stores.contains(requested);
    }

    bool overlaps(const package &other) const {
      if (stores.empty()) return other.supplies(store);
      return std::any_of(stores.begin(), stores.end(), [&](const auto &s) { return other.supplies(s); });
    }

    bool active() const { return enabled && granted && info.value("compatible", false) && info.at("trust") != "unreviewed"; }
    std::string status() const { return !enabled ? "disabled" : !info.value("compatible",false) ? "incompatible" : info.at("trust") == "unreviewed" ? "unreviewed" : !granted ? "denied" : "enabled"; }
  };

  inline void validate_png(const std::string &bytes) {
    require(bytes.size() >= 45 && bytes.starts_with("\x89PNG\r\n\x1a\n"), "Artwork must contain a PNG image");
    const auto word = [&](size_t pos) {
      uint32_t value = 0;
      for (size_t i = pos; i < pos + 4; ++i) value = (value << 8) | static_cast<unsigned char>(bytes[i]);
      return value;
    };
    static constexpr auto crc_table = [] {
      std::array<uint32_t, 256> table {};
      for (uint32_t i = 0; i < table.size(); ++i) {
        auto crc = i;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        table[i] = crc;
      }
      return table;
    }();
    bool pixels = false;
    for (size_t pos = 8; pos + 12 <= bytes.size();) {
      const auto length = word(pos);
      require(length <= bytes.size() - pos - 12, "Truncated PNG chunk");
      const std::string_view type {bytes.data() + pos + 4, 4};
      if (pos == 8 || type == "IHDR") {
        require(pos == 8 && type == "IHDR" && length == 13 &&
                word(16) > 0 && word(16) <= 4096 && word(20) > 0 && word(20) <= 4096, "Unsupported PNG header");
      }
      require(type != "acTL" && type != "fcTL" && type != "fdAT", "Supply a still PNG image");
      uint32_t crc = 0xffffffffu;
      for (size_t i = pos + 4; i < pos + 8 + length; ++i)
        crc = crc_table[(crc ^ static_cast<unsigned char>(bytes[i])) & 255] ^ (crc >> 8);
      require((crc ^ 0xffffffffu) == word(pos + 8 + length), "PNG checksum mismatch");
      pos += length + 12;
      if (type == "IDAT" && length > 0) pixels = true;
      if (type == "IEND") {
        require(length == 0 && pos == bytes.size() && pixels, "Incomplete PNG image");
        return;
      }
    }
    throw std::invalid_argument("Incomplete PNG image");
  }

  inline package inspect(std::string raw, std::string origin, std::string pin) {
    require(!raw.empty() && raw.size() <= max_package, "Package exceeds 768 KiB");
    auto spec = parse(raw);
    const auto id = label(spec.at("id"));
    require(valid_id(id), "Invalid package ID");
    const auto sha = digest(raw);
    require(pin.empty() || pin == sha, "The supplied SHA-256 does not match these bytes");
    const bool included = included_pins.contains(id) && included_pins.at(id) == sha;
    const bool known = included || reviewed_launcher_pack(id, sha) || (reviewed.contains(id) && reviewed.at(id) == sha);
    require(origin == "file" || ((origin == "repository" || origin == "community") && pin == sha) || (origin == "bundled" && known), "Package provenance is unavailable");
    const auto kind = label(spec.at("kind"));
    const auto version = label(spec.at("version"));
    version_numbers(version);
    require(spec.at("api").is_number_integer(), "Expected a catalog API version");
    require(spec.at("api") != 2 || kind == "source", "API 2 supports game sources only");
    require(spec.at("api") != 3 || kind == "artwork", "API 3 supports artwork providers only");
    require(spec.at("api") != 4 || (kind == "source" && id == "steam"), "API 4 requires the native Steam source");
    const bool autofill = spec.at("api") == 13;
    require(!autofill || (kind == "artwork" && (id == "steamgriddb" || id == "libretro-artwork")), "Unsupported automatic artwork adapter");
    require(spec.at("api") != 12 || (kind == "artwork" && id == "launchbox-library"), "API 12 requires LaunchBox Library");
    require(spec.at("api") != 10 || (kind == "artwork" && id == "libretro-artwork"), "API 10 requires Libretro artwork");
    require(spec.at("api") != 7 || (kind == "artwork" && (id == "es-de-library" || id == "wikimedia")), "Unsupported art import source");
    require(spec.at("api") != 5 || (kind == "source" && id == "heroic-epic"), "API 5 requires the Heroic source");
    require(spec.at("api") != 9 || (kind == "source" && (id == "rom-folders" || id == "linux-game-shortcuts")), "Unsupported local game source");
    require(spec.at("api") != 8 || (kind == "tool" && id == "mangohud"), "API 8 requires the MangoHud tool");
    require(spec.at("api") != 11 || (kind == "tool" && id == "game-save-backups"), "API 11 requires the Game Save Backups tool");
    require(spec.at("api") != 6 || (kind == "source" && (id == "eden" || id == "lutris")), "API 6 requires the Eden or Lutris source");
    package p;
    p.raw = std::move(raw);
    p.pin = std::move(pin);
    p.info = {{"id", id}, {"kind", kind}, {"name", label(spec.at("name"))}, {"version", version},
              {"publisher", label(spec.at("publisher"))}, {"included", included && origin != "community"}, {"origin", origin}, {"digest", sha}, {"api", spec.at("api")},
              {"compatible", compatible_api(spec.at("api"),kind,id)}, {"trust", origin == "community" ? "community-pinned" : known ? "reviewed" : origin == "repository" ? "repository-pinned" : p.pin.empty() ? "unreviewed" : "pinned"}};
    if (!p.info.at("compatible").get<bool>()) {
      p.info["access"] = "Unavailable on this catalog API";
      return p;
    }
    const bool account_art = spec.at("api") == 15;
    const bool native_art = spec.at("api") == 14 || account_art;
    if (native_art) {
      const auto scope = account_art ? "steam-selected-account-grid-v1" : id == "steam" ? "steam-publisher-cache-v1" : "lutris-cover-icon-v1";
      if (account_art) p.info["steam_account_artwork"] = true;
      require(spec.at("artwork") == scope, "Unsupported native artwork scope");
      p.info["native_artwork"] = scope;
      spec.erase("artwork");  // Validate the rest against the original source recipe.
    }
    if (spec.at("api") == 11) {
      // The host owns the Ludusavi invocation. A package supplies no command, path, URL or environment.
      only_keys(spec, {"api","id","kind","name","publisher","version","tool","permissions"});
      require(spec.at("tool") == "ludusavi-save-backups" && spec.at("permissions") == json::array(
                {"preview-selected-game-saves","back-up-to-chosen-folder","restore-confirmed-backup"}),
              "Unsupported save backup tool or permissions");
      for (const auto *key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120), "Invalid tool label");
      p.info["tool"] = spec.at("tool");
      p.info["permissions"] = spec.at("permissions");
      p.info["access"] = "Use the Ludusavi already installed on this host for one saved game at a time: preview its save files, "
                         "back them up to a folder you choose and restore a backup you confirm. Polaris never installs Ludusavi "
                         "or syncs to a cloud, and goes online only when you ask it to download Ludusavi's save-location data.";
      return p;
    }
    if (spec.at("api") == 8) {
      only_keys(spec, {"api","id","kind","name","publisher","version","tool","permissions"});
      require(spec.at("tool") == "per-game-mangohud" &&
              spec.at("permissions") == json::array({"configure-selected-game-overlay"}), "Unsupported overlay tool or permissions");
      p.info["tool"] = spec.at("tool");
      p.info["permissions"] = spec.at("permissions");
      p.info["access"] = "Show published games and request MangoHud at launch for the games you choose.";
      return p;
    }
    if (spec.at("api") == 6 || spec.at("api") == 9 || (native_art && id == "lutris")) {
      only_keys(spec, {"api","id","kind","name","publisher","version","store","installations","recipe"});
      const bool eden = id == "eden";
      require(spec.at("store") == id && spec.at("installations") == json::array({"native","flatpak"}),
              "Unsupported Linux source or installation scope");
      const bool rom = id == "rom-folders";
      const json fixed = spec.at("api") == 9 ? json{{"files",rom ? "player-chosen-rom-folders" : "xdg-game-menu"},
          {"format",rom ? "rom-filenames-v1" : "desktop-entry-game-v1"}} : json{{"files",eden ? "eden-configured-game-folders" : "lutris-installed-database"},
                          {"format",eden ? "eden-qt-gamedirs-v1" : "lutris-pga-v1"}};
      require(spec.at("recipe") == fixed,"Unsupported Linux game source recipe");
      p.store = id;
      p.recipe = fixed;
      spec.at("installations").get_to(p.installations);
      p.info["store"] = id;
      p.info["installations"] = spec.at("installations");
      if (spec.at("api") == 9) {
        p.info["input_files"] = json::array({rom ? "Direct filenames in folders you add" : "Local application-menu .desktop entries"});
        p.info["access"] = rom ? "Check installed emulator presets and read game filenames directly in folders you choose. Each import requires your review."
                               : "Read installed native and Flatpak Game shortcuts from your Linux application menu. Review each game before adding its desktop launcher.";
        return p;
      }
      p.info["input_files"] = eden ? json::array({"qt-config.ini","direct .nro, .nsp and .xci filenames in configured game folders"})
                                   : json::array({"lutris.conf (database location only)","pga.db (installed game records)"});
      p.info["access"] = eden ? "Read Eden’s native and Flatpak game-folder settings and the names of NRO, NSP and XCI files directly in those folders. Game contents and keys stay private."
                              : "Check the Lutris database location and read installed game names and launch identities from the default native and Flatpak libraries. Runner configurations are excluded.";
      if (native_art) {
        p.info["input_files"].push_back("Lutris cover and launcher icon for the selected game");
        p.info["access"] = "Read installed games from the default Lutris database and copy the cover and launcher icon for each game you import. Only images named for its unique installed slug are eligible.";
      }
      return p;
    }
    if (spec.at("api") == 12) {
      only_keys(spec, {"api","id","kind","name","publisher","version","provider","permissions","roles"});
      require(spec.at("provider") == "local-launchbox" && spec.at("roles") == json::array({"poster","hero","logo"}) &&
              spec.at("permissions") == json::array({"read-selected-platform-xml","read-selected-local-images"}),
              "Unsupported LaunchBox access or image roles");
      for (const auto key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120),"Invalid provider label");
      p.info["import_source"] = spec.at("provider");
      p.info["roles"] = spec.at("roles");
      p.info["permissions"] = spec.at("permissions");
      p.info["access"] = "Read the platform list, game details and downloaded pictures in the LaunchBox folder you choose on this host. "
                         "You choose which details and pictures to save. Works offline.";
      return p;
    }
    if (spec.at("api") == 10 || (autofill && id == "libretro-artwork")) {
      only_keys(spec, {"api","id","kind","name","publisher","version","provider","permissions","roles"});
      auto permissions = json::array({"read-selected-system-database","read-selected-box-art"});
      if (autofill) permissions.push_back("fill-missing-artwork");
      require(spec.at("provider") == "libretro" && spec.at("permissions") == permissions &&
              spec.at("roles") == json::array({"poster"}), "Unsupported Libretro artwork access");
      for (const auto key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120), "Invalid provider label");
      p.info["import_source"] = "libretro";
      p.info["permissions"] = permissions;
      p.info["roles"] = spec.at("roles");
      p.info["access"] = autofill ? "Fill missing box art for saved ROMs with an exact reviewed system and edition. You can turn automatic fill off." : "Read the Libretro database for the system you select. Previewing box art requests the chosen edition from Libretro’s thumbnail repository.";
      return p;
    }
    if (spec.at("api") == 7) {
      only_keys(spec, {"api","id","kind","name","publisher","version","provider","permissions","roles"});
      const bool local = id == "es-de-library";
      require(spec.at("provider") == (local ? "selected-gamelist" : "wikimedia"), "Unsupported art import source");
      const auto perms = local ? json::array({"read-selected-gamelist","read-selected-media"}) :
                                 json::array({"search-selected-game","read-licensed-media"});
      const auto roles = local ? json::array({"poster","hero","logo"}) : json::array({"hero","logo"});
      require(spec.at("permissions") == perms && spec.at("roles") == roles, "Unsupported art import permissions or roles");
      for (const auto *key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120), "Invalid provider label");
      p.info["import_source"] = spec.at("provider");
      p.info["permissions"] = perms;
      p.info["roles"] = roles;
      p.info["access"] = local ? "Read the gamelist and local pictures you choose for one saved game" :
        "Send your search to Wikidata and read credited game images from Wikimedia Commons when you choose them";
      return p;
    }
    if (spec.at("api") == 3 || (autofill && id == "steamgriddb")) {
      only_keys(spec, {"api","id","kind","name","publisher","version","provider","permissions","roles"});
      require(id == "steamgriddb" && spec.at("provider") == "steamgriddb", "Unsupported online artwork provider");
      auto permissions = json::array({"lookup-selected-game","read-provider-artwork"});
      if (autofill) permissions.push_back("fill-missing-artwork");
      require(spec.at("permissions") == permissions &&
              spec.at("roles") == json::array({"poster","hero","logo","icon"}), "Unsupported artwork permissions or roles");
      for (const auto key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120), "Invalid provider label");
      p.info["provider"] = spec.at("provider");
      p.info["roles"] = spec.at("roles");
      p.info["permissions"] = spec.at("permissions");
      p.info["access"] = autofill ? "Send saved game titles or Steam IDs to SteamGridDB and fill missing artwork for exact matches. You can turn automatic fill off." : "Send a selected game title or search to SteamGridDB and read artwork you choose";
      return p;
    }
    if (spec.at("api") == 2) {
      only_keys(spec, {"api","id","kind","name","publisher","version","input","launch"});
      const auto &input = spec.at("input"), &launch = spec.at("launch");
      only_keys(input, {"capability","id_key","title_key"});
      only_keys(launch, {"action","target_key"});
      require(input.at("capability") == "json-object-values" && launch.at("action") == "desktop-id",
              "Unsupported input capability or launch action");
      std::set<std::string> fields;
      for (const auto &v : {input.at("id_key"),input.at("title_key"),launch.at("target_key")}) {
        const auto key = label(v,32);
        require(contract::identifier(key) && fields.insert(key).second, "Invalid or repeated source field");
      }
      for (const auto *key : {"name","publisher"}) require(contract::display_text(label(spec.at(key)),120), "Invalid source label");
      p.recipe = input;
      p.recipe["target_key"] = launch.at("target_key");
      p.info["access"] = "Read this plugin’s records for this profile and propose approved desktop applications";
      return p;
    }
    if (spec.at("api") == 5) {
      only_keys(spec, {"api","id","kind","name","publisher","version","stores","installations","recipe"});
      require(spec.at("stores") == json::array({"epic","gog","amazon","sideload"}) &&
              spec.at("installations") == json::array({"native","flatpak"}), "Unsupported Heroic store or installation scope");
      const auto &recipe = spec.at("recipe");
      require(recipe == json{{"files","heroic-installed-libraries"},{"format","heroic-store-records-v1"}},
              "Unsupported Heroic input recipe");
      p.recipe = recipe;
      p.store = "heroic";  // Select the whole package for an individual source review.
      spec.at("stores").get_to(p.stores);
      spec.at("installations").get_to(p.installations);
      p.info["stores"] = spec.at("stores");
      p.info["installations"] = spec.at("installations");
      auto &files = p.info["input_files"] = json::array();
      for (const auto &input : heroic_inputs) {
        if (input.installed) files.push_back(input.installed);
        files.push_back(input.library);
      }
      p.info["access"] = "Read Epic and GOG installed lists and library caches, the Amazon (Nile) library cache, and the sideload library in native and Flatpak Heroic. Only installed games are offered for review.";
      return p;
    }
    if (kind == "source") {
      if (spec.at("api") == 4 || (native_art && id == "steam")) {
        only_keys(spec, {"api","id","kind","name","publisher","version","store","installations","library_folders","recipe"});
        require(spec.at("store") == "steam" && spec.at("installations") == (account_art ? json::array({"native","flatpak"}) : json::array({"native"})) &&
                spec.at("library_folders") == "player-approved-registered-native", "Unsupported Steam folder scope");
        p.info["library_folders"] = spec.at("library_folders");
      } else {
        only_keys(spec, {"api","id","kind","name","publisher","version","store","installations","recipe"});
      }
      p.store = label(spec.at("store"));
      const bool steam = p.store == "steam";
      require(steam || p.store == "lutris" || p.store == "epic" || p.store == "gog" || p.store == "amazon" || p.store == "sideload", "Unsupported source capability");
      const auto &installs = spec.at("installations");
      require(installs.is_array() && !installs.empty() && installs.size() <= 2, "Choose a supported installation");
      for (const auto &install : installs) {
        require(install == "native" || ((!steam || account_art) && install == "flatpak"), "Unsupported installation scope");
        require(p.installations.insert(install.get<std::string>()).second, "Duplicate installation scope");
      }
      if (steam) {
        const auto &r = spec.at("recipe");
        only_keys(r, {"files","format","id_key","name_key","require_key","require_value","min_id","exclude_names_containing"});
        require(r.at("files") == "steam-appmanifests" && r.at("format") == "valve-kv1", "Unsupported source input or format");
        for (auto key : {"id_key","name_key","require_key"}) {
          const auto field = label(r.at(key), 48);
          require(std::all_of(field.begin(),field.end(),[](unsigned char c) { return std::isalnum(c) || c == '_'; }), "Invalid record field");
        }
        label(r.at("require_value"),32);
        require(r.at("min_id").is_number_unsigned() && r.at("min_id").get<uint64_t>() <= UINT32_MAX, "Invalid minimum record ID");
        const auto &excluded = r.at("exclude_names_containing");
        require(excluded.is_array() && excluded.size() <= 16, "Invalid title filters");
        for (const auto &value : excluded) label(value,64);
        p.recipe = r;
      } else {
        // API 1's original Epic capability predates explicit recipes. Preserve
        // its reviewed record selector when restoring that first repository.
        if (!spec.contains("recipe") && p.store == "epic") {
          p.recipe = {{"files","heroic-legendary-installed"},{"format","json-object-values"},
            {"id_key","app_name"},{"name_key","title"},{"match_object_key",true},{"require_key","is_dlc"},{"require_value",false}};
        } else if (!spec.contains("recipe")) {
          p.info["compatible"] = false;
        } else {
          const auto &r = spec.at("recipe");
          if (p.store == "epic") {
            only_keys(r, {"files","format","id_key","name_key","match_object_key","require_key","require_value"});
            require(r.at("files") == "heroic-legendary-installed" && r.at("format") == "json-object-values" &&
                    r.at("match_object_key") == true && r.at("require_value").is_boolean(), "Unsupported installed-record recipe");
            label(r.at("require_key"),48);
          } else {
            only_keys(r, {"files","format","id_key","fallback_id_key","name_key"});
            require(p.store == "lutris" && r.at("files") == "lutris-game-configs" &&
                    r.at("format") == "yaml-top-level-scalars", "Unsupported launcher record recipe");
            label(r.at("fallback_id_key"),48);
          }
          label(r.at("id_key"),48);
          label(r.at("name_key"),48);
          p.recipe = r;
        }
      }
      p.info["store"] = p.store;
      static const std::map<std::string, std::string> source_access = {
        {"steam", "Read installed Steam app manifests in native Linux library roots"},
        {"lutris", "Read top-level fields from installed Lutris game configurations"},
        {"epic", "Read Heroic records for games installed from the Epic Games Store"},
        {"gog", "Read Heroic records for games installed from GOG"},
        {"amazon", "Read Heroic records for games installed from Amazon Games"},
        {"sideload", "Read Heroic records for installed sideloaded games"},
      };
      p.info["access"] = source_access.at(p.store);
      p.info["installations"] = p.installations;
      if (p.info.contains("library_folders")) {
        p.info["default_access"] = native_art ? "Read installed Steam app manifests and copy available publisher artwork from the local Steam library cache for games you import." : "Read installed app manifests in the default native Steam library.";
        p.info["access"] = "Read native Steam app manifests in additional registered folders you approve individually. All additional folders start off.";
        if (account_art) p.info["default_access"] = "Read installed native and Flatpak Steam games and their cached publisher artwork. For custom posters, heroes and logos, choose one Steam installation and account separately. Account artwork starts off.";
      }
    } else if (kind == "tool") {
      only_keys(spec, {"api","id","kind","name","publisher","version","group_by"});
      p.group_by = label(spec.at("group_by"));
      require(p.group_by == "source" || p.group_by == "game-category", "Unknown library summary field");
      p.info["group_by"] = p.group_by;
      p.info["access"] = "Count visible library entries by " + p.group_by;
    } else {
      require(kind == "artwork", "Unknown catalog adapter");
      only_keys(spec, {"api","id","kind","name","publisher","version","records"});
      const auto &records = spec.at("records");
      require(records.is_array() && !records.empty() && records.size() <= 128, "Invalid artwork record count");
      std::set<std::string> titles;
      for (const auto &row : records) {
        only_keys(row, {"id","title","credit","images","metadata"});
        const auto key = label(row.at("id"));
        image_record r {label(row.at("title")), label(row.at("credit"), 256), {}};
        require(valid_id(key) && !p.records.contains(key) && titles.insert(r.title).second, "Duplicate or invalid artwork match");
        if (auto fields = row.find("metadata"); fields != row.end()) {
          only_keys(*fields, {"platform","region","players","genres","tags"});
          for (const auto &[field, value] : fields->items()) {
            if (field == "genres" || field == "tags") {
              require(value.is_array() && !value.empty() && value.size() <= 20, "Invalid metadata list");
              for (const auto &item : value) r.metadata[field].push_back(label(item, 80));
            } else {
              r.metadata[field] = label(value, 80);
            }
          }
        }
        const auto images = row.value("images", json::object());
        only_keys(images, {"poster","hero","logo","icon"});
        require(!images.empty() || !r.metadata.empty(), "Supply an image or game information");
        for (const auto &[kind_name, data] : images.items()) {
          auto bytes = decode64(data.get<std::string>(), max_package);
          validate_png(bytes);
          r.images.emplace(kind_name, std::move(bytes));
        }
        p.records.emplace(key, std::move(r));
      }
      p.info["access"] = "Match library titles and supply packaged pictures and game information";
    }
    return p;
  }

  inline constexpr size_t max_repository_index = 64 * 1024;
  inline constexpr size_t max_community_repositories = 16;
  // Independent release pin for the plugin kit's packaged Game Library selection.
  inline constexpr std::string_view polaris_marketplace_index = "a2462b83847381e01406509388e7dfeeaaa789e20554ff0bdddf4564afeccd6a";

  struct repository_document {
    std::string sha, version;
    std::map<std::string,json> rows;
  };

  inline repository_document parse_repository_index(const std::string &bytes) {
    require(!bytes.empty() && bytes.size() <= max_repository_index, "Repository index exceeds 64 KiB or is empty.");
    repository_document index;
    index.sha = digest(bytes);
    const auto doc = parse(bytes);
    only_keys(doc, {"schema","version","packages"});
    require(doc.at("schema").is_number_integer() && doc.at("schema") == 1, "Unsupported repository index");
    index.version = label(doc.at("version"),32);
    version_numbers(index.version);
    const auto &rows = doc.at("packages");
    require(rows.is_array() && rows.size() <= 64, "Invalid repository inventory");
    for (const auto &row : rows) {
      only_keys(row, {"id","name","version","kind","api","path","bytes","sha256"});
      const auto id = label(row.at("id"),64);
      label(row.at("name"));
      version_numbers(label(row.at("version"),32));
      const auto sha = row.at("sha256").get<std::string>();
      require(valid_id(id) && valid_digest(sha) && row.at("path") == "packages/" + sha + ".json", "Invalid repository object address");
      require(row.at("api").is_number_unsigned() && row.at("api").get<uint64_t>() > 0 &&
              row.at("bytes").is_number_unsigned() && row.at("bytes").get<uint64_t>() > 0 &&
              row.at("bytes").get<uint64_t>() <= max_package, "Invalid repository object size or API");
      require(row.at("kind") == "source" || row.at("kind") == "artwork" || row.at("kind") == "tool", "Unsupported repository kind");
      require(index.rows.emplace(id,row).second, "Duplicate repository package ID");
    }
    return index;
  }

  inline package indexed_package(const json &row, std::string raw, const std::string &origin, const std::string &index_sha) {
    const auto sha = row.at("sha256").get<std::string>();
    require(raw.size() == row.at("bytes").get<size_t>(), "Repository object length changed.");
    auto result = inspect(std::move(raw), origin, sha);
    for (const auto *key : {"id","name","version","kind","api"})
      require(row.at(key) == result.info.at(key), "Package differs from its index entry");
    result.repository_index = index_sha;
    return result;
  }

  struct community_repository {
    repository_address address;
    std::string id, raw;
    repository_document index;

    community_repository(repository_address location, std::string bytes):
        address(std::move(location)), id(digest(address.url)), raw(std::move(bytes)), index(parse_repository_index(raw)) {}

    json summary() const {
      return {{"source_id",id},{"url",address.url},{"origin",address.origin},{"version",index.version},
              {"index_sha256",index.sha},{"package_count",index.rows.size()}};
    }

    void append_offers(json &offers) const {
      for (const auto &[package_id,item] : index.rows) {
        auto row = item;
        row.update(json{{"origin","community"},{"trust","community-pinned"},{"included",false},{"digest",item.at("sha256")},
                        {"compatible",compatible_api(item.at("api"),item.at("kind"),package_id)},{"source_id",id},
                        {"repository_origin",address.origin},{"repository_url",address.url},{"index_sha256",index.sha}});
        offers.push_back(std::move(row));
      }
    }

    const json &selection(const json &body) const {
      require(body.at("source_id") == id && body.at("index_sha256") == index.sha,
              "The repository changed. Refresh and review the current version.");
      const auto it = index.rows.find(body.at("repository").get<std::string>());
      require(it != index.rows.end() && it->second.at("sha256") == body.at("package_sha256"),
              "This package changed. Review the current offer.");
      return it->second;
    }
  };

  inline void bind_community_package(package &p, const repository_address &address, const std::string &id) {
    require(p.info.at("origin") == "community" && id == digest(address.url) && valid_digest(p.repository_index),
            "Invalid community package receipt.");
    p.info.update(json{{"source_id",id},{"repository_url",address.url},{"repository_origin",address.origin},
                       {"index_sha256",p.repository_index}});
  }

  struct state {
    bool artwork_autofill = true;
    uint64_t revision = 0;
    std::map<std::string, package> packages;
    std::map<std::string, std::shared_ptr<const community_repository>> repositories;

    std::shared_ptr<const community_repository> repository(const json &request) const {
      const auto found = repositories.find(request.at("source_id").get<std::string>());
      require(found != repositories.end(), "This repository is no longer connected.");
      return found->second;
    }

    fs::path profile;
    std::map<std::string, std::set<std::string>> hidden; // deliberate source -> saved UUIDs in this library
    std::vector<std::string> order;
    std::map<std::string, std::map<std::string, std::string>> matches; // artwork only
    std::string error;
    using folder_bindings = std::map<std::string,std::string>;
    static bool valid_folder_binding(const std::string &value) {
      return value.size() == 128 && valid_digest(value.substr(0,64)) && valid_digest(value.substr(64));
    }
    // Old snapshots can retire only the exact decisions they observed.
    std::function<void(uint64_t,const folder_bindings &)> retire_steam_folders;

    bool allows(std::string_view store, std::string_view install = {}) const {
      if (!error.empty() || store.empty()) return false;
      for (const auto &[id,p] : packages)
        if (p.supplies(store) && p.active() && (install.empty() || p.installations.contains(std::string(install)))) return true;
      return false;
    }

    bool visible_uuid(const std::string &uuid) const {
      if (!error.empty()) return false;
      for (const auto &[id,uuids] : hidden) if (uuids.contains(uuid)) return false;
      return true;
    }
    bool visible(const json &app) const { return visible_uuid(field_text(app,"uuid")); }

    const package *mangohud_tool() const {
      const auto it = packages.find("mangohud");
      if (!error.empty() || it == packages.end() || it->second.info.value("tool", "") != "per-game-mangohud") return nullptr;
      return &it->second;
    }

    bool requests_mangohud(const std::string &uuid) const {
      const auto *tool = mangohud_tool();
      return tool && tool->active() && tool->overlay_games.contains(uuid) && visible_uuid(uuid);
    }

    // Format 1 combined permission and visibility. Freeze only the saved rows
    // that this profile already withheld, never future rows with similar metadata.
    void migrate_visibility(const json &bindings, const json &rows) {
      require(bindings.is_object() && bindings.size() <= 6 && rows.is_array(), "Invalid previous source inventory");
      for (const auto &[store,owner] : bindings.items()) {
        const std::string id = label(owner,64);
        require(valid_id(id) && (store == "steam" || store == "lutris" || store == "epic" || store == "gog" ||
          store == "amazon" || store == "sideload"), "Invalid previous source binding");
        const auto p = packages.find(id);
        require(p == packages.end() || p->second.store == store, "Invalid previous package binding");
        for (const auto &row : rows) {
          const auto source = field_text(row,"source");
          const bool steam = store == "steam", lutris = store == "lutris";
          if (steam || lutris) {
            if (!source_named(source,store) || field_text(row,steam ? "steam-appid" : "lutris-slug").empty()) continue;
          } else if (!heroic_source(source) || field_text(row,"heroic-store") != store || field_text(row,"heroic-app-name").empty()) continue;
          const auto scope = steam ? "native" : field_text(row,lutris ? "lutris-install" : "heroic-install");
          if (p != packages.end() && p->second.enabled && p->second.granted &&
              (scope.empty() ? p->second.installations.size() == 2 : p->second.installations.contains(scope))) continue;
          const auto uuid = field_text(row,"uuid");
          require(!uuid.empty(),"Cannot migrate a hidden game without a saved identity");
          hidden[id].insert(uuid);
        }
      }
      for (const auto &[id,p] : packages)
        if (!p.store.empty()) require(bindings.value(p.store,"") == id, "Invalid previous source binding");
    }

    json serialize() const {
      json pkgs = json::object();
      for (const auto &[id, p] : packages) {
        pkgs[id] = {{"raw", p.raw}, {"origin", p.info.at("origin")}, {"pin", p.pin},
                    {"enabled", p.enabled}, {"granted", p.granted}, {"repository_index", p.repository_index}};
        if (p.info.contains("repository_kind")) pkgs[id]["repository_kind"] = p.info.at("repository_kind");
        if (p.info.at("origin") == "community") {
          pkgs[id]["repository_url"] = p.info.at("repository_url");
          pkgs[id]["source_id"] = p.info.at("source_id");
        }
        if (!p.steam_folders.empty()) pkgs[id]["steam_folders"] = p.steam_folders;
        if (p.steam_account) {
          const auto &a = *p.steam_account;
          pkgs[id]["steam_art_account"] = {{"installation",a.installation},{"number",a.number},{"binding",a.binding}};
        }
        if (!p.rom_folders.empty()) pkgs[id]["rom_folders"] = p.rom_folders;
        if (!p.overlay_games.empty()) pkgs[id]["overlay_games"] = p.overlay_games;
        if (!p.tool_state.is_null()) pkgs[id]["tool_state"] = p.tool_state;
      }
      json result = {{"format", 2}, {"revision", revision}, {"packages", std::move(pkgs)}, {"hidden", hidden}, {"order", order}, {"matches", matches}};
      if (!artwork_autofill) result["artwork_autofill"] = false;
      for (const auto &[id,repo] : repositories)
        result["repositories"][id] = {{"url",repo->address.url},{"index_sha256",repo->index.sha},{"index",repo->raw}};
      return result;
    }

    static state restore(const json &doc, const fs::path &apps_file) {
      require(doc.at("format") == 1 || doc.at("format") == 2, "Unknown catalog state format");
      state s;
      doc.at("revision").get_to(s.revision);
      s.artwork_autofill = doc.value("artwork_autofill", true);
      doc.at("order").get_to(s.order);
      doc.at("matches").get_to(s.matches);
      if (doc.contains("repositories")) {
        const auto &repos = doc.at("repositories");
        require(repos.is_object() && repos.size() <= max_community_repositories, "Invalid saved repositories.");
        for (const auto &[id,row] : repos.items()) {
          auto repo = std::make_shared<community_repository>(repository_address::parse(row.at("url").get<std::string>()),
                                                            row.at("index").get<std::string>());
          require(repo->id == id && row.at("index_sha256") == repo->index.sha, "Invalid saved repository receipt.");
          s.repositories.emplace(id,std::move(repo));
        }
      }
      for (const auto &[id, row] : doc.at("packages").items()) {
        auto p = inspect(row.at("raw"), row.at("origin"), row.at("pin"));
        require(p.info.at("id") == id, "Invalid installed package");
        p.repository_index = row.value("repository_index", "");
        require(p.info.at("origin") != "repository" || valid_digest(p.repository_index), "Missing installed repository receipt");
        if (row.contains("repository_kind")) {
          require(p.info.at("origin") == "repository" && row.at("repository_kind") == "polaris", "Invalid packaged catalog receipt");
          p.info["repository_kind"] = "polaris";
        }
        if (p.info.at("origin") == "community")
          bind_community_package(p, repository_address::parse(row.at("repository_url").get<std::string>()), row.at("source_id"));
        row.at("enabled").get_to(p.enabled);
        row.at("granted").get_to(p.granted);
        if (row.contains("overlay_games")) {
          const auto &games = row.at("overlay_games");
          require(p.info.value("tool", "") == "per-game-mangohud" && games.is_array() &&
                  games.size() <= 4096, "Invalid saved overlay selections");
          for (const auto &game : games) {
            const auto uuid = game.get<std::string>();
            require(game_artwork::is_valid_uuid(uuid) && p.overlay_games.insert(uuid).second, "Invalid saved overlay game");
          }
        }
        if (row.contains("rom_folders")) {
          const auto &folders = row.at("rom_folders");
          require(id == "rom-folders" && p.info.at("api") == 9 && p.granted && folders.is_object() && folders.size() <= 32,
                  "Invalid saved ROM folders");
          for (const auto &[key,folder] : folders.items()) {
            only_keys(folder, {"path","preset","installation","device","inode"});
            require(valid_digest(key) && folder.at("path").is_string() && folder.at("preset").is_string() &&
                    (folder.at("installation") == "native" || folder.at("installation") == "flatpak") &&
                    folder.at("device").is_number_unsigned() && folder.at("inode").is_number_unsigned(), "Invalid saved ROM folder");
          }
          p.rom_folders = folders;
        }
        if (row.contains("tool_state")) {
          require(valid_tool_state(p.info.value("tool", ""), row.at("tool_state")), "Invalid saved tool state");
          p.tool_state = row.at("tool_state");
        }
        if (row.contains("steam_art_account")) {
          const auto &a = row.at("steam_art_account");
          only_keys(a,{"installation","number","binding"});
          steam_art_account choice {a.at("installation"),a.at("number"),a.at("binding")};
          require(p.granted && p.info.contains("steam_account_artwork") && p.installations.contains(choice.installation) &&
                  valid_steam_account(choice.number) && valid_digest(choice.binding), "Invalid saved Steam artwork account");
          p.steam_account = std::move(choice);
        }
        if (row.contains("steam_folders")) {
          const auto &folders = row.at("steam_folders");
          require(p.granted && p.info.contains("library_folders") && folders.is_object() && folders.size() <= 64,
                  "Invalid saved Steam folder approvals");
          folders.get_to(p.steam_folders);
          for (const auto &[key,binding] : p.steam_folders)
            require(valid_digest(key) && valid_folder_binding(binding), "Invalid saved Steam folder identity");
        }
        for (const auto &[other_id, other] : s.packages)
          require(!p.overlaps(other), "Conflicting saved source capabilities");
        s.packages.emplace(id, std::move(p));
      }
      require(s.packages.size() <= 32, "Invalid catalog inventory");
      std::set<std::string> artwork;
      for (const auto &[id, p] : s.packages) {
        if (p.info.at("kind") == "artwork") artwork.insert(id);
      }
      require(s.order.size() == artwork.size() && std::set(s.order.begin(), s.order.end()) == artwork, "Invalid artwork order");
      if (doc.at("format") == 1) s.migrate_visibility(doc.at("sources"),parse(read_bytes(apps_file,max_state)).at("apps"));
      else {
        doc.at("hidden").get_to(s.hidden);
        for (const auto &[id,rows] : s.hidden) {
          require(valid_id(id) && !rows.empty(), "Invalid saved visibility");
          for (const auto &uuid : rows) require(!uuid.empty() && uuid.size() <= 64, "Invalid hidden identity");
        }
      }
      return s;
    }
  };

  // An immutable snapshot lets a listing finish on one generation while another
  // client updates a package. Only the host writes the sidecar, next to apps.json.
  class registry {
    struct storage {
      std::mutex mutex;
      fs::path path;
      std::shared_ptr<const state> current;
    };
    static void persist(storage &store, std::shared_ptr<state> next) {
      ++next->revision;
      const auto bytes = next->serialize().dump();
      require(bytes.size() <= max_state, "Catalog is full");
      atomic_write(store.path,bytes);
      store.current = std::move(next);
      autofill::notify();
    }
  public:
    registry(const registry &) = delete;
    registry &operator=(const registry &) = delete;
    registry(fs::path apps_file, fs::path reference, fs::path included_assets = {}):
        reference_(std::move(reference)), included_assets_(std::move(included_assets)) {
      store_->path = apps_file.string() + ".catalog-v1.json";
      state s;
      try {
        if (fs::exists(store_->path)) s = state::restore(parse(read_bytes(store_->path, max_state)),apps_file);
      } catch (const std::exception &e) {
        s.error = "Cannot read the saved catalog. Restore the catalog sidecar before editing.";
      }
      // Two separately configured library files can share a parent directory.
      // Only the default filename uses the directory itself as its profile.
      s.profile = apps_file.filename() == "apps.json" ? apps_file.parent_path() : fs::path(apps_file.string() + ".catalog-profile");
      s.retire_steam_folders = [weak = std::weak_ptr<storage>(store_)](uint64_t revision, const state::folder_bindings &stale) {
        if (stale.empty()) return;
        const auto store = weak.lock();
        require(bool(store), "Catalog closed. Refresh Steam folders.");
        std::lock_guard lock(store->mutex);
        require(store->current->revision == revision, "Folder access changed. Refresh Steam folders.");
        auto next = std::make_shared<state>(*store->current);
        auto &bindings = next->packages.at("steam").steam_folders;
        for (const auto &[id,identity] : stale)
          if (const auto it = bindings.find(id); it != bindings.end() && it->second == identity) bindings.erase(it);
        persist(*store,std::move(next));
      };
      store_->current = std::make_shared<const state>(std::move(s));
    }

    std::shared_ptr<const state> snapshot() const {
      std::lock_guard lock(store_->mutex);
      return store_->current;
    }

    struct repository_index : repository_document {
      fs::path mirror;
      bool packaged = false;
    };

    repository_index browse() const {
      repository_index index;
#ifdef __linux__
      // A configured mirror owns this slot, including when it is broken or offline.
      // Only an absent reference selects the host's installation directory.
      index.packaged = !included_assets_.empty() && fs::symlink_status(reference_).type() == fs::file_type::not_found;
#endif
      if (index.packaged) {
        index.mirror = fs::canonical(included_assets_) / "marketplace";
        index.sha = polaris_marketplace_index;
      } else {
        const auto ref = parse(read_catalog_file(reference_, 4096));
        only_keys(ref, {"mirror","index_sha256"});
        index.mirror = fs::path(ref.at("mirror").get<std::string>());
        index.sha = ref.at("index_sha256").get<std::string>();
        require(index.mirror.is_absolute() && index.mirror == index.mirror.lexically_normal() && valid_digest(index.sha),
                "Configure a local repository and its independently verified index SHA-256");
        const auto relative = reference_.lexically_relative(index.mirror);
        require(relative.empty() || *relative.begin() == "..", "Keep the trusted reference outside the mirror");
      }
      const auto bytes = read_catalog_file(index.mirror / "index.json", max_repository_index);
      require(digest(bytes) == index.sha, "Repository index differs from the trusted reference");
      static_cast<repository_document &>(index) = parse_repository_index(bytes);
      return index;
    }

    package included_package(const std::string &id) const {
      const auto pin = included_pins.find(id);
      require(pin != included_pins.end() && !included_assets_.empty(), "This package is not included with the host.");
      // The path comes entirely from the host installation and the compiled included IDs.
      const auto raw = read_bytes(included_assets_ / ("catalog-" + id + ".json"), max_package);
      auto result = inspect(raw, "bundled", pin->second);
      require(result.info.at("id") == id, "The included package differs from its host receipt.");
      return result;
    }

    void initialize_fresh_library() {
      std::lock_guard lock(store_->mutex);
      if (store_->current->revision || !store_->current->error.empty() ||
          fs::symlink_status(store_->path).type() != fs::file_type::not_found) return;
      auto next = std::make_shared<state>(*store_->current);
      for (const auto &[id, pin] : included_pins) {
        auto p = included_package(id);
        p.granted = true;
        if (p.info.at("kind") == "artwork") next->order.push_back(id);
        next->packages.emplace(id, std::move(p));
      }
      ++next->revision;
      atomic_write(store_->path, next->serialize().dump(), write_target::initial_catalog);
      store_->current = std::move(next);
    }

    package candidate(const json &request) const {
      require(!request.contains("source_id"), "Review the package from its community repository first.");
      if (request.contains("repository")) {
        const auto index = browse();
        require(request.at("index_sha256") == index.sha, "The repository changed. Browse again.");
        const auto &row = index.rows.at(request.at("repository").get<std::string>());
        const auto sha = row.at("sha256").get<std::string>();
        const auto size = row.at("bytes").get<size_t>();
        auto p = indexed_package(row, read_catalog_file(index.mirror / "packages" / (sha + ".json"), size), "repository", index.sha);
        if (index.packaged) {
          if (p.info.at("included") == true) return included_package(p.info.at("id").get<std::string>());
          p.info["repository_kind"] = "polaris";
        }
        return p;
      }
      if (request.contains("bundled")) return included_package(label(request.at("bundled"), 64));
      return inspect(decode64(request.at("file").get<std::string>(), max_package), "file", request.value("pin", ""));
    }

    json listing(const state &s, bool include_available = false) const {
      json rows = json::array();
      for (const auto &[id,p] : s.packages) {
        auto row = p.info;
        row.update(json{{"state",p.status()},{"installed",true},{"enabled",p.enabled},{"granted",p.granted}});
        rows.push_back(std::move(row));
      }
      json result = {{"packages",rows},{"available",json::array()},{"order",s.order},{"hidden_sources",json::array()},{"repositories",json::array()},
                     {"revision",s.revision},{"host_api",host_api},{"error",s.error}};
      for (const auto &[id,repo] : s.repositories) result["repositories"].push_back(repo->summary());
      for (const auto &[id,uuids] : s.hidden) result["hidden_sources"].push_back(id);
      if (include_available) {
        std::map<std::string, json> offers;
        try {
          const auto index = browse();
          result["index_sha256"] = index.sha;
          result["repository_version"] = index.version;
          for (const auto &[id, item] : index.rows) {
            if (index.packaged && included_pins.contains(id) && item.at("sha256") == included_pins.at(id)) continue;
            auto row = item;
            row.update(json{{"origin","repository"},{"trust","repository-pinned"},{"included",false},{"digest",row.at("sha256")},
                            {"compatible",compatible_api(row.at("api"),row.at("kind"),id)}});
            if (index.packaged) row["repository_kind"] = "polaris";
            offers.emplace(id, std::move(row));
          }
        } catch (const std::exception &e) { result["repository_error"] = e.what(); }
        if (!included_assets_.empty()) for (const auto &[id, pin] : included_pins) {
          try {
            auto p = included_package(id);
            const auto other = offers.find(id);
            if (other == offers.end() || other->second.at("digest") == pin ||
                version_numbers(p.info.at("version").get<std::string>()) >= version_numbers(other->second.at("version").get<std::string>()))
              offers.insert_or_assign(id, std::move(p.info));
          } catch (const std::exception &) {
            result["included_error"] = "An included package could not be verified. Check the Polaris installation.";
          }
        }
        for (auto &[id, row] : offers) result["available"].push_back(std::move(row));
        for (const auto &[id,repo] : s.repositories) repo->append_offers(result["available"]);
      }
      return result;
    }

    void edit_repository(const json &request, std::shared_ptr<const community_repository> received = {}) {
      std::lock_guard lock(store_->mutex);
      const auto &current = *store_->current;
      require(current.error.empty(), "Catalog storage is unavailable");
      require(request.at("revision") == current.revision, "Catalog changed. Review the current repositories.");
      auto next = std::make_shared<state>(current);
      const auto action = request.at("action");
      if (action == "repository-remove") {
        next->repositories.erase(current.repository(request)->id);
      } else {
        require(received != nullptr, "Preview the repository first.");
        if (action == "repository-add") {
          require(request.at("index_sha256") == received->index.sha && received->address.url ==
                  repository_address::parse(request.at("url").get<std::string>()).url, "The index changed. Preview it again.");
          require(!current.repositories.contains(received->id), "This repository is already connected.");
          require(current.repositories.size() < max_community_repositories, "Remove a repository before adding another.");
        } else {
          require(action == "repository-refresh", "Unsupported repository action.");
          const auto previous = current.repository(request);
          require(previous->id == received->id, "The connected repository changed.");
          if (previous->index.sha == received->index.sha) return;
        }
        const auto id = received->id;
        next->repositories.insert_or_assign(id,std::move(received));
      }
      persist(*store_,std::move(next));
    }

    void change(const json &req, const std::set<std::string> &reviewed_hide = {}, std::optional<package> prepared = {}) {
      const auto action = req.at("action").get<std::string>();
      const auto id = req.at("id").get<std::string>();
      std::lock_guard lock(store_->mutex);
      require(store_->current->error.empty(), "Catalog storage is unavailable");
      require(req.at("revision") == store_->current->revision, "Catalog changed. Refresh and review the current version.");
      auto next = std::make_shared<state>(*store_->current);
      auto it = next->packages.find(id);
      if (action == "install" || action == "update") {
        auto p = prepared ? std::move(*prepared) : candidate(req);
        if (req.contains("source_id")) {
          const auto source = next->repository(req);
          const auto &row = source->selection(req);
          require(p.info.at("source_id") == source->id && p.repository_index == source->index.sha &&
                  p.info.at("digest") == row.at("sha256"), "Review the package from the current repository.");
        }
        require(p.info.at("id") == id && req.at("confirmed") == p.info.at("digest"), "Review these exact package bytes first");
        require(p.info.at("trust") != "unreviewed", "Supply an independent SHA-256 before installing this package");
        require(p.info.at("compatible") == true, "Package requires a different catalog API");
        if (action == "update") {
          require(it != next->packages.end(), "Install this package first");
          const auto &old = it->second;
          require(p.info.value("source_id","") == old.info.value("source_id",""),
                  "An update must come from the original repository. Remove the installed plugin first to change sources.");
          const bool heroic_upgrade = id == "heroic-epic" && old.info.at("api") == 1 && old.store == "epic" &&
            p.info.at("api") == 5 && old.installations == p.installations;
          require(old.info.at("kind") == p.info.at("kind") && (old.store == p.store || heroic_upgrade) &&
                  old.info.value("provider", "") == p.info.value("provider", "") &&
                  old.info.value("import_source", "") == p.info.value("import_source", ""), "An update cannot change the adapter or store");
          require(old.info.value("tool", "") == p.info.value("tool", ""), "An update cannot change the tool");
          if (old.info.at("api") != p.info.at("api") && (old.info.at("api") == 13 || p.info.at("api") == 13))
            require(p.info.at("api") == 13 && ((id == "steamgriddb" && old.info.at("api") == 3) ||
                                                (id == "libretro-artwork" && old.info.at("api") == 10)),
                    "Remove the installed artwork adapter before choosing a different permission model.");
          p.overlay_games = old.overlay_games;
          p.tool_state = old.tool_state;
          if (old.info.at("api") == 15 || p.info.at("api") == 15) {
            require(id == "steam" && p.info.at("api") == 15 && (old.info.at("api") == 14 || old.info.at("api") == 15) &&
                    old.recipe == p.recipe && old.info.at("library_folders") == p.info.at("library_folders"),
                    "Steam account artwork requires the original Steam publisher source and a fresh grant");
          } else if (old.info.at("api") == 14 || p.info.at("api") == 14) {
            const auto &prior = old.info.at("api");
            require(p.info.at("api") == 14 && old.installations == p.installations && old.recipe == p.recipe &&
                    old.info.value("library_folders","") == p.info.value("library_folders","") &&
                    (prior == 14 || (id == "lutris" && prior == 6) || (id == "steam" && prior == 4)),
                    "Incompatible native artwork source update");
          } else if (old.info.at("api") != p.info.at("api") && (old.info.at("api") == 6 || p.info.at("api") == 6))
            require(id == "lutris" && old.info.at("api") == 1 && p.info.at("api") == 6 &&
                    old.recipe.value("files","") == "lutris-game-configs" && old.installations == p.installations,
                    "Incompatible Lutris permission change");
          else if (old.info.at("api") == 4 || p.info.at("api") == 4)
            require(p.info.at("api") == 4 && (old.info.at("api") == 1 || old.info.at("api") == 4) &&
                    old.store == "steam" && old.installations == p.installations, "Incompatible Steam permission change");
          require(version_numbers(p.info.at("version").get<std::string>()) >
                  version_numbers(old.info.at("version").get<std::string>()), "An update must have a newer version");
          p.enabled = old.enabled;
        } else {
          require(it == next->packages.end() && next->packages.size() < 32, "Already installed or catalog is full");
        }
        require(!req.value("grant",false), "Install the reviewed bytes first, then grant access separately");
        if (!p.store.empty()) for (const auto &[other_id,other] : next->packages)
          require(other_id == id || !p.overlaps(other), "Another installed package supplies this discovery capability");
        if (action == "install" && p.info.at("kind") == "artwork") next->order.push_back(id);
        next->packages.insert_or_assign(id, std::move(p));
      } else if (action == "hide") {
        require(!reviewed_hide.empty() && valid_id(id), "Preview the saved games to hide");
        next->hidden[id].insert(reviewed_hide.begin(),reviewed_hide.end());
      } else if (action == "undo-hide") {
        require(next->hidden.erase(id) == 1, "No saved hide to undo");
      } else {
        require(it != next->packages.end(), "Package is missing");
        auto &p = it->second;
        if (action == "remove") {
          std::erase(next->order, id);
          next->packages.erase(it);
        } else if (action == "enable" || action == "disable") {
          p.enabled = action == "enable";
        } else if (action == "grant" || action == "revoke") {
          p.granted = action == "grant";
          if (!p.granted) { p.steam_folders.clear(); p.steam_account.reset(); p.rom_folders.clear(); }
        } else if (action == "priority") {
          auto pos = std::find(next->order.begin(), next->order.end(), id);
          require(pos != next->order.end() && pos != next->order.begin(), "Already first or not an artwork provider");
          std::iter_swap(pos, pos - 1);
        } else if (action == "match") {
          const auto uuid = label(req.at("uuid"), 64);
          const auto record = req.at("record").get<std::string>();
          require(p.active() && p.info.at("kind") == "artwork" && (record.empty() || p.records.contains(record)), "Artwork match unavailable");
          if (record.empty()) {
            if (auto game = next->matches.find(uuid); game != next->matches.end()) {
              game->second.erase(id);
              if (game->second.empty()) next->matches.erase(game);
            }
          } else {
            next->matches[uuid][id] = record;
          }
        } else {
          throw std::invalid_argument("Unknown catalog action");
        }
      }
      persist(*store_,std::move(next));
    }

    void set_artwork_autofill(uint64_t revision, bool enabled) {
      std::lock_guard lock(store_->mutex);
      require(store_->current->error.empty() && store_->current->revision == revision, "Catalog changed. Refresh the artwork settings.");
      if (store_->current->artwork_autofill == enabled) return;
      auto next = std::make_shared<state>(*store_->current);
      next->artwork_autofill = enabled;
      persist(*store_, std::move(next));
    }

    // Replace one active tool's saved decisions. The caller validated next_state for that tool.
    void set_tool_state(uint64_t revision, const std::string &id, const std::string &tool, json next_state) {
      std::lock_guard lock(store_->mutex);
      const auto &current = *store_->current;
      require(revision == current.revision, "Plugin access changed. Review the game again.");
      const auto it = current.packages.find(id);
      require(current.error.empty() && it != current.packages.end() && it->second.active() &&
              it->second.info.value("tool", "") == tool && valid_tool_state(tool, next_state),
              "Install the tool and grant access first.");
      if (it->second.tool_state == next_state) return;
      auto next = std::make_shared<state>(current);
      next->packages.at(id).tool_state = std::move(next_state);
      persist(*store_, std::move(next));
    }

    void set_mangohud(uint64_t revision, const std::string &uuid, bool enabled) {
      std::lock_guard lock(store_->mutex);
      const auto &current = *store_->current;
      require(revision == current.revision, "Plugin access changed. Review the game again.");
      const auto *tool = current.mangohud_tool();
      require(tool && tool->active() && current.visible_uuid(uuid) && game_artwork::is_valid_uuid(uuid),
              "Install MangoHud and grant access to manage a published game.");
      if (tool->overlay_games.contains(uuid) == enabled) return;
      auto next = std::make_shared<state>(current);
      auto &games = next->packages.at("mangohud").overlay_games;
      if (enabled) {
        require(games.size() < 4096, "The overlay game list is full.");
        games.insert(uuid);
      } else {
        games.erase(uuid);
      }
      persist(*store_, std::move(next));
    }

    void set_rom_folder(uint64_t revision, const std::string &key, const json *folder) {
      std::lock_guard lock(store_->mutex);
      const auto &current = *store_->current;
      const auto it = current.packages.find("rom-folders");
      require(current.error.empty() && revision == current.revision && it != current.packages.end() &&
              it->second.active() && it->second.info.at("api") == 9 && valid_digest(key), "ROM folder access changed. Open the folder settings again.");
      auto next = std::make_shared<state>(current);
      auto &folders = next->packages.at("rom-folders").rom_folders;
      if (folder) {
        require(folders.size() < 32 && !folders.contains(key), "This folder and preset have already been added, or the folder list is full.");
        folders[key] = *folder;
      } else require(folders.erase(key) == 1, "The folder has already been removed.");
      persist(*store_,std::move(next));
    }

    void set_steam_account(uint64_t revision, std::optional<steam_art_account> account) {
      std::lock_guard lock(store_->mutex);
      require(store_->current->revision == revision, "Steam access changed. Show the accounts again.");
      auto next = std::make_shared<state>(*store_->current);
      auto &p = next->packages.at("steam");
      require(p.active() && p.info.contains("steam_account_artwork"), "Connect the current Steam source first.");
      if (account) require(p.installations.contains(account->installation) && valid_steam_account(account->number) &&
                           valid_digest(account->binding), "Invalid Steam artwork account.");
      p.steam_account = std::move(account);
      persist(*store_,std::move(next));
    }

    void set_steam_folder(uint64_t revision, const std::string &id, const std::optional<std::string> &binding) {
      std::lock_guard lock(store_->mutex);
      require(store_->current->revision == revision, "Folder access changed. Refresh Steam folders.");
      auto next = std::make_shared<state>(*store_->current);
      auto &p = next->packages.at("steam");
      require(p.active() && p.info.contains("library_folders") && valid_digest(id), "Steam folder access is unavailable");
      if (binding) {
        require(state::valid_folder_binding(*binding) && p.steam_folders.size() < 64 && p.steam_folders.emplace(id,*binding).second,
                "Folder approval changed. Refresh Steam folders.");
      } else {
        require(p.steam_folders.erase(id) == 1, "Folder access was already removed.");
      }
      persist(*store_,std::move(next));
    }

  private:
    fs::path reference_, included_assets_;
    std::shared_ptr<storage> store_ = std::make_shared<storage>();
  };

  inline std::shared_ptr<registry> for_library(const fs::path &apps_file, const fs::path &reference, const fs::path &included_assets = {}) {
    static std::mutex mutex;
    static std::map<fs::path, std::shared_ptr<registry>> libraries;
    std::lock_guard lock(mutex);
    auto &catalog = libraries[apps_file];
    if (!catalog) catalog = std::make_shared<registry>(apps_file, reference, included_assets);
    return catalog;
  }

  inline json summary(const state &s, const std::string &id, const json &apps) {
    const auto p = s.packages.find(id);
    require(p != s.packages.end() && p->second.active() && !p->second.group_by.empty(),
            "Enable the tool and grant library summary access first");
    json counts = json::object();
    size_t total = 0;
    for (const auto &app : apps) {
      if (!app.is_object() || !s.visible(app)) continue;
      auto group = field_text(app, p->second.group_by.c_str());
      if (group.empty()) group = p->second.group_by == "source" ? "manual" : "unclassified";
      counts[group] = counts.value(group, size_t {0}) + 1;
      ++total;
    }
    return {{"total", total}, {"groups", counts}};
  }
}  // namespace library_catalog
