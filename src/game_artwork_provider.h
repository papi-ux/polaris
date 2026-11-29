#pragma once

#include "game_artwork.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace game_artwork::providers {
  /**
   * The network operation a caller must perform. Provider planning is pure:
   * this module never reads configuration, injects credentials, or performs I/O.
   */
  enum class operation_e {
    download,
    search,
    list,
  };

  struct request_t {
    provider_e provider;
    operation_e operation;
    std::optional<kind_e> kind;
    std::string url;
    bool requires_authorization;
  };

  struct candidate_t {
    kind_e kind;
    source_e source;
    std::string url;
  };

  /** One SteamGridDB image a player can pick for a kind. Both URLs are allowlisted. */
  struct choice_candidate_t {
    kind_e kind;
    std::string asset_url;  ///< the image an apply stores, the one parse_steamgriddb_assets returns for this entry
    std::string preview_url;  ///< SteamGridDB's thumbnail when it sends one, otherwise asset_url
    std::string artist;
    std::string asset_id;
  };

  /** Sanitized metadata safe to expose for a caller-selected provider match. */
  struct match_candidate_t {
    std::string provider;
    std::string provider_game_id;
    std::string title;
    std::optional<std::string> steam_appid;
    std::optional<unsigned int> release_year;
    double confidence;
  };

  struct transport_response_t {
    unsigned int status_code;
    std::vector<unsigned char> body;
    // Empty means the request URL was the effective URL. A transport that
    // follows a redirect must report the final URL for a second allowlist check.
    std::string final_url;
    std::int64_t retry_after_seconds = 0;
  };

  using transport_t = std::function<std::optional<transport_response_t>(
    const request_t &request,
    std::uintmax_t maximum_bytes
  )>;

  struct execution_options_t {
    std::optional<source_e> destination_source;
    bool force_replace = false;
    std::function<void(const asset_t &)> on_published;
  };

  /**
   * Execute allowlisted download requests with caller-injected I/O.
   *
   * Each kind is isolated: successful images are atomically moved into the
   * deterministic cache, while failed/invalid/oversized responses leave no
   * partial file and do not remove valid cached artwork. The returned vector is
   * the complete valid cache state, including assets that existed beforehand.
   * Automatic Steam/SteamGridDB assets honor Remove artwork before download and
   * again at publication, including when force_replace is set. Explicit overrides do not.
   */
  [[nodiscard]] std::vector<asset_t> execute_download_plan(
    const std::filesystem::path &appdata,
    std::string_view uuid,
    const std::vector<request_t> &requests,
    const transport_t &transport,
    const execution_options_t &options = {}
  );

  /** Plan deterministic downloads from Steam's public app-art CDN. */
  std::vector<request_t> plan_steam_assets(std::string_view appid);

  /** Resolve current Steam library asset filenames, falling back to legacy URLs on metadata failure. */
  std::vector<request_t> plan_steam_library_assets(std::string_view appid, const transport_t &transport);
  std::vector<request_t> parse_steam_library_assets(std::string_view appid, std::string_view response_body);

  /** Plan the first SteamGridDB lookup without embedding the API key. */
  std::optional<request_t> plan_steamgriddb_search(std::string_view title);

  /**
   * The SteamGridDB game an automatic lookup may take from a search answer: a unique result
   * whose title equals the entry's title once case, spacing, punctuation and trademark signs
   * are ignored. A result that is only similar is never taken, so an entry SteamGridDB does not
   * know, such as Low Res Desktop, gets no artwork instead of another game's (Low Magic Age).
   */
  std::string automatic_title_key(std::string_view title);
  std::optional<std::uint64_t> select_steamgriddb_title_match(std::string_view title, std::string_view response_body);

  /** Plan SteamGridDB's exact game lookup for a Steam app id, without embedding the API key. */
  std::optional<request_t> plan_steamgriddb_steam_game(std::string_view steam_appid);

  /** The game id in a SteamGridDB answer for games/steam/{appid}. */
  std::optional<std::uint64_t> parse_steamgriddb_steam_game_id(std::string_view response_body);

  /**
   * The SteamGridDB game automatic artwork may use for an entry, asking the transport at most
   * twice: the exact lookup by Steam app id when the entry has one, then a title search whose
   * result must match the title exactly. When neither finds the entry, nothing is downloaded.
   */
  std::optional<std::uint64_t> automatic_steamgriddb_game(
    std::string_view title,
    std::string_view steam_appid,
    const transport_t &transport
  );

  /**
   * Parse ranked SteamGridDB search metadata into a bounded, sanitized type.
   * Provider URLs, scores, credentials, and all other raw fields are discarded.
   */
  std::vector<match_candidate_t> parse_steamgriddb_match_candidates(
    std::string_view query,
    std::string_view response_body,
    std::size_t maximum_candidates
  );

  /** Plan one SteamGridDB metadata request per supported artwork kind. */
  std::vector<request_t> plan_steamgriddb_assets(std::uint64_t game_id);

  /** Parse and allowlist artwork URLs from a SteamGridDB metadata response. */
  std::vector<candidate_t> parse_steamgriddb_assets(kind_e kind, std::string_view response_body);

  /**
   * Parse the same metadata response into at most maximum_choices pickable images,
   * in provider order, deduplicated by the image an apply would store.
   */
  std::vector<choice_candidate_t> parse_steamgriddb_choices(
    kind_e kind,
    std::string_view response_body,
    std::size_t maximum_choices,
    bool use_full_image = false
  );
}
