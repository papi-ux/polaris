// A review opens one player-selected LaunchBox platform on the host.
#pragma once
#include "library_catalog_art_import.h"

#if defined(__linux__) && defined(POLARIS_BUILD_GIO)
namespace library_catalog::launchbox {
  inline constexpr auto id = "launchbox-library";

  std::string access_key(const state &policy, const json &request, const fs::path &profile);
  // Folder/platform tokens are shared by the games in the current review. Search
  // results and choices use the ordinary per-game generation and Apply receipts.
  json open_folder(const std::string &access, const json &request);
  json open_platform(const std::string &access, const json &request);
  json search(const std::string &access, const art_import::scope &scope, const json &request);
  json record(const std::string &access, const art_import::scope &scope, const json &request);
  json fields(const art_import::scope &scope, const json &request);
  art_import::proposal choose(const art_import::scope &scope, const json &request);
}
#endif
