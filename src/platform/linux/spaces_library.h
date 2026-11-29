#pragma once
#ifdef __linux__
#include "multiseat_container_backend.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace multiseat::spaces {
  // The host's library reader may grant artwork access for one title in this Space.
  // The serialized scanner response contains only target and name.
  enum class artwork_access_e { cache_only, steam_library_assets };
  struct library_game_t {
    std::string target, name;
    artwork_access_e artwork_access = artwork_access_e::cache_only;
    bool operator==(const library_game_t &) const = default;
  };
  struct library_t {
    bool available = false;
    std::vector<library_game_t> games;
  };
  using library_reader_t = std::function<library_t(std::string_view)>;
  [[nodiscard]] library_reader_t make_library_reader(std::vector<container::profile_t> profiles,
    std::function<std::unique_ptr<container::host_t>()> factory);
  struct game_identity_t {
    std::string profile, target;
    bool operator==(const game_identity_t &) const = default;
  };
  [[nodiscard]] std::string game_identity(std::string_view profile, std::string_view target);
  [[nodiscard]] std::optional<game_identity_t> parse_game_identity(std::string_view identity);
  // A scanner lists titles in its own family's grammar, so the family decides
  // which targets are a title. The default is the one every Space had before.
  [[nodiscard]] std::optional<library_t> decode_library(std::string_view payload,
    runtime_profile_e family = runtime_profile_e::steam);
  // Catalog v1 grants access to host files only. Volume discovery is unavailable.
  [[nodiscard]] library_t read_steam_library(container::host_t &host, const container::profile_t &profile);
  [[nodiscard]] library_t read_profile_library(container::host_t &host, const container::profile_t &profile);
  /** Whether a reviewed capability can inspect the specified profile family. */
  [[nodiscard]] bool has_library(runtime_profile_e profile);
  [[nodiscard]] std::string_view steam_library_scanner();
  [[nodiscard]] std::string_view heroic_library_scanner();
  [[nodiscard]] std::string_view lutris_library_scanner();
  /** The reader for one family's home, empty for a family that has none. */
  [[nodiscard]] std::string_view library_scanner(runtime_profile_e profile);
}
#endif
