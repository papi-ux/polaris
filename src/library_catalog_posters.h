#pragma once

#include "config.h"
#include "game_artwork.h"
#include "process.h"

namespace library_catalog {
  namespace fs = std::filesystem;
  inline fs::path legacy_covers_directory(const fs::path &appdata) {
    const auto configured_parent = fs::path(config::sunshine.config_file).parent_path();
    return (configured_parent.empty() ? appdata : configured_parent) / "covers";
  }

  inline fs::path configured_artwork_image(const std::string &image_path, bool utility) {
    const fs::path configured = image_path;
    if (!utility && !configured.empty() &&
        (configured.lexically_normal() == "box.png" || configured.lexically_normal() == proc::validate_app_image_path({}))) return {};
    if (configured.empty() || configured.is_absolute()) {
      return configured;
    }

    // A relative name is a bundled image: a runtime-injected entry's, or a launcher's such as
    // lutris.png and heroic.png. Artwork resolution must use the same validated path as the
    // legacy cover endpoint; read against the working directory the name found nothing, so a
    // launcher had no poster in Nova and a title such as "Virtual Display" fell through to a
    // coincidental SteamGridDB game match.
    const auto validated = proc::validate_app_image_path(image_path);
    // A generic box is not a poster for an ordinary game. Relative package roots
    // (including AppImage) must otherwise reach the same checked reader as an installed host.
    if (!utility && validated == proc::validate_app_image_path({})) return configured;
    return proc::artwork_read_path(validated);
  }

  inline fs::path configured_artwork_image(const proc::ctx_t &app) {
    return configured_artwork_image(proc::presentation_image_path(app), proc::uses_bundled_utility_artwork(app));
  }

  inline std::vector<game_artwork::local_candidate_t> local_artwork_candidates(const std::string &uuid,
      const std::string &steam_appid, const fs::path &configured, const fs::path &appdata) {
    auto candidate = game_artwork::select_legacy_poster(legacy_covers_directory(appdata), uuid, steam_appid, configured);
    if (!candidate) return {};
    const auto file = candidate->path.filename().string();
    if (file == "steam.png" || file == "lutris.png" || file == "heroic.png") {
      candidate->bundled_launcher_poster = candidate->path == proc::artwork_read_path(proc::resolve_bundled_asset(file));
    }
    return {*candidate};
  }

  inline std::vector<game_artwork::local_candidate_t> local_artwork_candidates(const proc::ctx_t &app, const fs::path &appdata) {
    return local_artwork_candidates(app.uuid, app.steam_appid, configured_artwork_image(app), appdata);
  }

  inline void promote_local_artwork_poster(const proc::ctx_t &app, const fs::path &appdata) {
    const auto candidates = local_artwork_candidates(app, appdata);
    const bool bundled_utility = proc::uses_bundled_utility_artwork(app);
    // An entry whose image was cleared stops showing the copy of the old one.
    (void) game_artwork::retire_orphaned_local_poster(appdata, app.uuid, candidates);
    bool candidate_already_cached = false;
    if (bundled_utility && !candidates.empty()) {
      const auto cached_before = game_artwork::scan_cached_assets(appdata, app.uuid);
      candidate_already_cached = std::any_of(
        cached_before.begin(), cached_before.end(), [&](const auto &asset) {
          return asset.kind == game_artwork::kind_e::poster &&
                 asset.source == candidates.front().source;
        });
    }
    // A changed image replaces its copy, so a second cover pick reaches Nova.
    if (!candidates.empty() &&
        ((bundled_utility && !candidate_already_cached) ||
         game_artwork::local_poster_needs_copy(appdata, app.uuid, candidates.front()))) {
      (void) game_artwork::cache_local_poster(appdata, app.uuid, candidates.front());
    }
    if (bundled_utility) {
      // Old builds searched utility and desktop titles as if they were games (Virtual
      // Display -> Virtual Boy: Wario Land, Low Res Desktop -> Low Magic Age). Retire only that
      // automatic cache, whether or not the bundled image could be copied as the local poster:
      // no game's artwork belongs on these entries. An explicit Artwork Studio override remains
      // authoritative and can still be cleared back to the bundled image.
      (void) game_artwork::remove_cached_source_assets(
        appdata, app.uuid, game_artwork::source_e::steamgriddb);
    }
  }

}  // namespace library_catalog
