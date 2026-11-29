#include "spaces_library.h"
#ifdef __linux__
#include "multiseat_profile_network.h"
#include "src/utility.h"
#include "src/uuid.h"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <set>

namespace multiseat::spaces {
  namespace {
    bool token(std::string_view value) {
      return !value.empty() && value.size() <= 128 &&
        value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string_view::npos;
    }
    constexpr std::size_t bound = 2 * 1024 * 1024;
  }
  library_reader_t make_library_reader(std::vector<container::profile_t>,
    std::function<std::unique_ptr<container::host_t>()>) {
    return [](std::string_view) { return library_t{}; };
  }

  std::string game_identity(std::string_view profile, std::string_view target) {
    return token(profile) && container::any_launcher_target(target) ?
      "space." + std::string(profile) + "." + std::string(target) : "";
  }
  std::optional<game_identity_t> parse_game_identity(std::string_view identity) {
    if (!identity.starts_with("space.")) return std::nullopt;
    identity.remove_prefix(6);
    const auto split = identity.find('.');
    if (split == std::string_view::npos) return std::nullopt;
    const auto profile = identity.substr(0, split), target = identity.substr(split + 1);
    if (!token(profile) || !container::any_launcher_target(target)) return std::nullopt;
    return game_identity_t{std::string(profile), std::string(target)};
  }
  std::optional<library_t> decode_library(std::string_view payload, runtime_profile_e family) {
    try {
      if (payload.size() > bound) return std::nullopt;
      std::vector<std::set<std::string>> keys;
      const auto value = nlohmann::json::parse(payload, [&](int depth, auto event, auto &item) {
        using event_t = nlohmann::json::parse_event_t;
        if (depth > 4) throw std::invalid_argument("library nesting");
        if (event == event_t::object_start) keys.emplace_back();
        if (event == event_t::key && !keys.back().insert(item.template get<std::string>()).second)
          throw std::invalid_argument("duplicate library field");
        if (event == event_t::object_end) keys.pop_back();
        return true;
      });
      if (!value.is_object() || value.size() != 2 || !value.at("schema").is_number_unsigned() || value.at("schema") != 1 ||
          !value.at("games").is_array() || value.at("games").size() > 4096) return std::nullopt;
      library_t result{true, {}};
      std::set<std::string> ids;
      for (const auto &game : value.at("games")) {
        if (!game.is_object() || game.size() != 2) return std::nullopt;
        const auto target = game.at("target").get<std::string>(), name = game.at("name").get<std::string>();
        // A title in this family's own grammar. The tile that opens the
        // launcher is offered by the host, never listed by a scanner.
        if (!container::valid_launcher_target(family, target) || target == container::launcher_sentinel(family) ||
            name.empty() || name.size() > 512 ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }) ||
            !ids.insert(target).second) return std::nullopt;
        result.games.push_back({target, name});
      }
      return result;
    } catch (...) { return std::nullopt; }
  }

  // The catalog v1 file capabilities apply only to host launcher metadata.
  // There is no reviewed capability to inspect a profile's container volume.
  std::string_view steam_library_scanner() { return {}; }
  std::string_view heroic_library_scanner() { return {}; }
  std::string_view lutris_library_scanner() { return {}; }
  std::string_view library_scanner(runtime_profile_e) { return {}; }
  bool has_library(runtime_profile_e) { return false; }
  library_t read_steam_library(container::host_t &, const container::profile_t &) { return {}; }
  library_t read_profile_library(container::host_t &, const container::profile_t &) { return {}; }

}
#endif
