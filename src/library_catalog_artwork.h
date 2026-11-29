#pragma once

#include "game_artwork.h"
#include "game_artwork_override.h"
#include "library_catalog.h"
#include "library_catalog_media_digest.h"

namespace library_catalog {
  struct picture {
    const package &provider;
    const image_record &record;
    const std::string &bytes;
    std::string key;
  };

  inline std::string correction(const state &s, const std::string &uuid, const std::string &id) {
    auto game = s.matches.find(uuid);
    if (game == s.matches.end()) return {};
    auto choice = game->second.find(id);
    return choice == game->second.end() ? std::string {} : choice->second;
  }

  struct matched_record {
    const package &provider;
    const image_record &record;
    std::string key;
  };

  // A deliberate correction takes precedence over automatic matches. Within
  // either group the player's provider order decides each individual field.
  template<class Supplies>
  inline std::optional<matched_record> select_record(const state &s, const std::string &uuid, const std::string &name,
                                                     bool automatic_allowed, Supplies supplies, const std::optional<std::string> &launcher = std::nullopt) {
    std::optional<matched_record> automatic;
    for (const auto &id : s.order) {
      const auto &p = s.packages.at(id);
      if (!p.active()) continue;
      const auto picked = correction(s, uuid, id);
      const bool official = launcher && reviewed_launcher_pack(id, p.info.value("digest", ""));
      if (picked.empty() && (automatic || (!automatic_allowed && !(official && !launcher->empty())))) continue;
      for (const auto &[key, row] : p.records) {
        const bool matches = !picked.empty() ? key == picked : official ? key == *launcher : row.title == name;
        if (!matches || !supplies(row)) continue;
        if (!picked.empty()) return matched_record {p, row, key};
        automatic.emplace(matched_record {p, row, key});
        break;
      }
    }
    return automatic;
  }

  inline std::optional<picture> choose_picture(const state &s, const std::string &uuid, const std::string &name,
                                               const std::string &kind, std::string_view existing, bool allow_title_match, const std::optional<std::string> &launcher = std::nullopt) {
    if (existing == "override" || existing == "local" || existing == "host") return {};
    const auto match = select_record(s, uuid, name, allow_title_match && existing.empty(), [&](const image_record &r) { return r.images.contains(kind); },launcher);
    if (!match) return {};
    return picture {match->provider, match->record, match->record.images.at(kind), match->key};
  }

  struct metadata_match {
    bool allow_title;
    std::optional<std::string> launcher;
  };

  // These suggestions are response-only. An automatic match never rewrites
  // an editable app, its title, its configured cover, or a launch identifier.
  inline json metadata_gaps(const state &s, const std::string &uuid, const std::string &name, const json &saved, const metadata_match &match) {
    json fields = json::object();
    if (s.order.empty()) return fields;
    for (const auto key : {"platform","region","players","tags","genres"}) {
      if (saved.contains(key)) continue;
      auto m = select_record(s, uuid, name, match.allow_title, [&](const image_record &r) { return r.metadata.contains(key); }, match.launcher);
      if (m) fields[key] = {{"value",m->record.metadata.at(key)}, {"provider_id",m->provider.info.at("id")},
                            {"provider_name",m->provider.info.at("name")}, {"package_digest",m->provider.info.at("digest")},
                            {"credit",m->record.credit}, {"match",m->key}};
    }
    return fields;
  }

  inline json compose_artwork(const state &s, json manifest, const std::string &uuid, const std::string &name, bool allow_title_match,
                              const std::optional<std::string> &launcher = std::nullopt, bool stock_poster = false) {
    if (s.order.empty() || !manifest.is_object() || !game_artwork::is_valid_uuid(uuid)) return manifest;
    auto &assets = manifest.at("assets");
    std::string salt;
    for (const auto kind : {"poster", "hero", "logo", "icon"}) {
      const auto existing = assets.find(kind);
      const auto source = existing == assets.end() ? std::string{} :
        existing->value("selection","") == "automatic" ? "catalog" : existing->value("source","");
      const bool replace_stock = stock_poster && std::string_view(kind) == "poster" && source == "local";
      const auto image = choose_picture(s, uuid, name, kind, replace_stock ? "" : source, allow_title_match, launcher);
      if (!image) continue;
      const auto &p = image->provider.info;
      if (replace_stock && !reviewed_launcher_pack(p.at("id"), p.at("digest"))) continue;
      // "local" is already understood by Artwork Studio v1. Attribution is additive.
      assets[kind] = {{"url", "/polaris/v1/games/" + uuid + "/artwork/" + kind}, {"source", "local"},
                      {"mime_type", "image/png"}, {"cached", true}, {"provider_id", p.at("id")},
                      {"provider_name", p.at("name")}, {"provider_version", p.at("version")}, {"package_digest", p.at("digest")},
                      {"credit", image->record.credit}, {"match", image->key}};
      salt += p.at("digest").get<std::string>() + "/" + image->key + "/" + kind + "|";
    }
    if (!salt.empty()) {
      manifest["revision"] = digest(manifest.at("revision").get<std::string>() + salt).substr(0, 16);
      manifest["state"] = assets.size() == 4 ? "cached" : "partial";
    }
    return manifest;
  }

  using media_posters = std::optional<std::vector<game_artwork::local_candidate_t>>;

  inline bool uses_stock_poster(const media_posters &configured, const std::optional<std::string> &launcher) {
    return launcher && configured && !configured->empty() && configured->front().bundled_launcher_poster &&
           configured->front().path.stem() == *launcher;
  }

  inline fs::path media_directory(const fs::path &appdata, const std::string &uuid, bool create = false) {
    require(game_artwork::is_valid_uuid(uuid), "Invalid game identity");
    const auto directory = game_artwork::cache_root(appdata) / uuid;
    for (const auto &part : {appdata, appdata / "artwork", game_artwork::cache_root(appdata), directory}) {
      auto type = fs::symlink_status(part).type();
      if (type == fs::file_type::not_found) {
        if (!create) return directory;
        fs::create_directory(part);
        type = fs::symlink_status(part).type();
      }
      require(type == fs::file_type::directory, "Artwork directory is unavailable");
    }
    return directory;
  }

  // A preview must never finish an interrupted Artwork Studio transaction.
  inline void require_readable_media(const fs::path &directory) {
    if (!fs::exists(directory)) return;
    for (const auto &entry : fs::directory_iterator(directory)) {
      const auto name = entry.path().filename().string();
      require(name != "override.transaction" && name != "override.transaction.tmp" &&
              !name.ends_with(".override-rollback"), "Artwork has an unfinished transaction. Try again after it is resolved.");
    }
  }

  inline fs::path media_credit_path(const fs::path &dir, const std::string &kind, bool automatic = false) {
    return dir / ((automatic ? "media-auto-" : "media-") + kind + ".json");
  }

  // The saved receipt describes a particular file generation. Unrelated Studio
  // writes and Remove artwork cannot inherit an older pick's attribution.
  inline json media_file_identity(const fs::path &file, const std::string &bytes) {
    return {{"size",bytes.size()}, {"stamp",fs::last_write_time(file).time_since_epoch().count()}, {"sha256",digest(bytes)}};
  }

  inline json saved_media_credit(const fs::path &dir, const game_artwork::asset_t &asset) {
    const auto receipt = media_credit_path(dir, std::string(game_artwork::kind_name(asset.kind)), asset.source == game_artwork::source_e::catalog);
    if (!fs::is_regular_file(fs::symlink_status(receipt)) || fs::file_size(asset.path) > game_artwork::maximum_asset_bytes) return nullptr;
    const auto records = parse(read_catalog_file(receipt, 16 * 1024));
    require(records.is_array() && records.size() <= 2, "Saved artwork credit is unavailable");
    const auto size = fs::file_size(asset.path);
    const auto stamp = fs::last_write_time(asset.path).time_since_epoch().count();
    for (const auto &row : records) {
      const auto &file = row.at("file");
      if (file.at("size") == size && file.at("stamp") == stamp &&
          file.at("sha256") == media_content_digest(asset.path, game_artwork::maximum_asset_bytes)) return row;
    }
    return nullptr;
  }

  using verified_media = std::map<std::string, std::string>;

  inline json add_media_credits(json manifest, const fs::path &dir, const std::vector<game_artwork::asset_t> &cached,
                                verified_media *verified = nullptr) {
    auto &assets = manifest.at("assets");
    std::string salt;
    for (const auto &img : cached) {
      const bool automatic = img.source == game_artwork::source_e::catalog;
      if (!automatic && img.source != game_artwork::source_e::override) continue;
      const std::string role(game_artwork::kind_name(img.kind));
      auto slot = assets.find(role);
      if (slot == assets.end()) continue;
      if (automatic ? slot->value("selection","") != "automatic" : (slot->at("source") != "override" || slot->contains("selection"))) continue;
      json record;
      try {
        record = saved_media_credit(dir, img);
      } catch (const std::exception &) {
        // A damaged optional receipt must not take the saved image out of the library.
        continue;
      }
      if (record.is_null()) continue;
      if (!record.contains("credit") || !record.at("credit").is_object()) continue;
      const auto &credit = record.at("credit");
      if (credit.contains("image_digest") && credit.at("image_digest") != record.at("file").at("sha256")) continue;
      if (verified) (*verified)[role] = record.at("file").at("sha256").get<std::string>();
      for (auto field : {"selection","provider_id","provider_name","provider_version","package_digest","match","credit","image_digest","provider_game_id","provider_asset_id","source_url","license_name","license_url"}) {
        if (credit.contains(field) && credit.at(field).is_string()) (*slot)[field] = credit.at(field);
      }
      salt += role + credit.dump();
      if (automatic) continue;
      auto &pick = manifest.at("override");
      if (std::find(pick["kinds"].begin(), pick["kinds"].end(), role) == pick["kinds"].end()) pick["kinds"].push_back(role);
      pick["active"] = true;
      pick["manual"] = true;
    }
    if (!salt.empty()) manifest["revision"] = digest(manifest.at("revision").get<std::string>() + salt).substr(0,16);
    return manifest;
  }

  inline json compose_saved_media(const fs::path &appdata, const state &s, const std::string &uuid,
                                  const std::string &name, bool utility, const std::vector<game_artwork::asset_t> &cached, bool lookup,
                                  verified_media *verified = nullptr, const std::optional<std::string> &launcher = std::nullopt,
                                  bool stock_poster = false) {
    auto manifest = game_artwork::make_manifest(uuid, cached);
    if (auto metadata = game_artwork::load_artwork_override(appdata, uuid))
      manifest = game_artwork::decorate_manifest_with_artwork_override(std::move(manifest), *metadata);
    // A pack may decorate a Desktop or utility only after the player picks its record.
    if (lookup) manifest = compose_artwork(s, std::move(manifest), uuid, name, !utility && (!launcher || launcher->empty()), launcher, stock_poster);
    return add_media_credits(std::move(manifest), game_artwork::cache_root(appdata) / uuid, cached, verified);
  }

  // The caller holds the normal Artwork Studio read lock through composition
  // and asset selection. Both transports use this identical manifest.
  inline json artwork_manifest(const fs::path &appdata, const state &s, const std::string &uuid,
                               const std::string &name, bool utility, const std::optional<std::string> &launcher = std::nullopt,
                               const media_posters &configured = std::nullopt) {
    auto cached = game_artwork::scan_cached_assets(appdata, uuid);
    if (utility) std::erase_if(cached, [](const auto &asset) { return asset.source == game_artwork::source_e::steamgriddb; });
    return compose_saved_media(appdata, s, uuid, name, utility, cached, game_artwork::automatic_artwork_lookup_enabled(appdata, uuid),
                               nullptr, launcher, uses_stock_poster(configured, launcher));
  }

  inline const std::string *packaged_bytes(const state &s, const json &manifest, const std::string &kind) {
    const auto &assets = manifest.at("assets");
    const auto image = assets.find(kind);
    if (image == assets.end() || image->value("source", "") != "local" || image->contains("selection") || !image->contains("provider_id")) return nullptr;
    const auto &p = s.packages.at(image->at("provider_id").get<std::string>());
    return &p.records.at(image->at("match").get<std::string>()).images.at(kind);
  }

  struct media_view {
    std::vector<game_artwork::asset_t> cached;
    json manifest;
    std::string revision;
    bool lookup;
    verified_media verified;
  };

  inline std::vector<game_artwork::asset_t> local_media_assets(const fs::path &appdata, const std::string &uuid,
                              bool utility, const media_posters &configured, const std::string &automatic_role = {}) {
    require_readable_media(media_directory(appdata, uuid));
    auto cached = game_artwork::scan_cached_assets(appdata, uuid);
    using source = game_artwork::source_e;
    using kind = game_artwork::kind_e;
    std::erase_if(cached, [&](const auto &a) {
      return (utility && a.source == source::steamgriddb) ||
             (a.source == source::override && game_artwork::kind_name(a.kind) == automatic_role) ||
             (configured && a.kind == kind::poster && (a.source == source::local || a.source == source::host));
    });
    // Resolve the saved entry's own poster without promoting or retiring a cache file.
    if (configured && !configured->empty()) {
      const auto &p = configured->front();
      if (const auto mime = game_artwork::image_mime_type(p.path)) cached.push_back({kind::poster, p.source, p.path, *mime});
    }
    return cached;
  }

  // The collection needs the winning roles and their cache revision. The base manifest
  // samples file edges. Full image reads and credit verification belong to the media route.
  inline json listed_artwork(const fs::path &appdata, const state &s, const std::string &uuid,
                             const std::string &name, bool utility, const media_posters &configured, const std::optional<std::string> &launcher) {
    const auto cached = local_media_assets(appdata, uuid, utility, configured);
    auto manifest = game_artwork::make_manifest(uuid, cached);
    if (game_artwork::automatic_artwork_lookup_enabled(appdata, uuid)) {
      manifest = compose_artwork(s, std::move(manifest), uuid, name, !utility && (!launcher || launcher->empty()),
                                 launcher, uses_stock_poster(configured, launcher));
    }
    return manifest;
  }

  inline media_view read_media(const fs::path &appdata, const state &s, const std::string &uuid, const std::string &name,
                              bool utility, const media_posters &configured, const std::string &automatic_role = {}, const std::optional<std::string> &launcher = std::nullopt) {
    auto cached = local_media_assets(appdata, uuid, utility, configured, automatic_role);
    bool lookup = game_artwork::automatic_artwork_lookup_enabled(appdata, uuid);
    verified_media verified;
    auto manifest = compose_saved_media(appdata, s, uuid, name, utility, cached, lookup, &verified, launcher, uses_stock_poster(configured, launcher));
    // Artwork Studio's older transaction records the verified match once for its set.
    if (manifest.contains("match")) {
      for (auto &[role, asset] : manifest.at("assets").items()) {
        if (asset.at("source") == "override" && !asset.contains("selection") &&
            fs::symlink_status(media_credit_path(game_artwork::cache_root(appdata) / uuid,role)).type() == fs::file_type::not_found) {
          asset["provider_name"] = manifest.at("match").at("provider");
        }
      }
    }
    auto revision = digest(json::array({uuid,name,lookup,manifest}).dump());
    return {std::move(cached),std::move(manifest),std::move(revision),lookup,std::move(verified)};
  }

  inline json media_candidates(const state &s, bool lookup) {
    auto choices = json::object();
    if (!lookup) return choices;
    for (const auto &id : s.order) {
      const auto &p = s.packages.at(id);
      if (!p.active() || p.info.at("kind") != "artwork") continue;
      for (const auto &[key,row] : p.records) for (const auto &[role,bytes] : row.images) {
        choices[role].push_back({{"provider_id",id},{"provider_name",p.info.at("name")},{"record",key},
          {"title",row.title},{"credit",row.credit},{"package_digest",p.info.at("digest")},{"image_digest",digest(bytes)}});
      }
    }
    return choices;
  }

  struct media_image {
    std::string bytes, mime;
    json credit;
  };

  inline media_image media_provider_image(const state &s, const json &body, const std::string &role, bool lookup) {
    const auto id = label(body.at("provider"),64), record = label(body.at("record"),64);
    const auto it = s.packages.find(id);
    require(lookup && it != s.packages.end() && it->second.active() && it->second.info.at("kind") == "artwork" &&
            it->second.info.at("digest") == body.at("package_digest"), "Artwork provider changed or access was revoked. Review again.");
    const auto &p = it->second;
    const auto row = p.records.find(record);
    require(row != p.records.end() && row->second.images.contains(role), "Provider image is unavailable");
    const auto &bytes = row->second.images.at(role);
    require(body.at("image_digest") == digest(bytes), "Provider image changed. Review again.");
    return {bytes,"image/png",{{"selection","provider"},{"provider_id",id},{"provider_name",p.info.at("name")},
      {"provider_version",p.info.at("version")},{"package_digest",p.info.at("digest")},{"match",record},{"credit",row->second.credit}}};
  }

  inline std::string media_base64(const std::string &bytes) {
    std::string encoded(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const auto len = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(encoded.data()),
      reinterpret_cast<const unsigned char *>(bytes.data()), static_cast<int>(bytes.size()));
    require(len >= 0, "Could not prepare image"); encoded.resize(static_cast<size_t>(len));
    return encoded;
  }

  inline std::optional<media_image> current_media_image(const state &s, const media_view &view, const std::string &role) {
    const auto &assets = view.manifest.at("assets");
    if (!assets.contains(role)) return std::nullopt;
    const auto &asset = assets.at(role);
    std::string bytes;
    if (const auto *packaged = packaged_bytes(s, view.manifest, role)) bytes = *packaged;
    else {
      const auto image = std::find_if(view.cached.begin(),view.cached.end(),[&](const auto &c) {
        return game_artwork::kind_name(c.kind)==role && (asset.value("selection","") == "automatic" ?
          c.source == game_artwork::source_e::catalog : game_artwork::source_name(c.source)==asset.at("source").get_ref<const std::string &>());
      });
      require(image != view.cached.end(), "Saved image is unavailable");
      bytes = read_catalog_file(image->path, game_artwork::maximum_asset_bytes);
      // The filesystem may be edited outside the host's artwork lock between
      // composition and delivery. Bind the advertised credit to the actual response.
      if (const auto expected = view.verified.find(role); expected != view.verified.end())
        require(digest(bytes) == expected->second, "Saved artwork changed. Reload its preview.");
    }
    return media_image {std::move(bytes), asset.at("mime_type").get<std::string>(), asset};
  }

  inline json media_preview(const std::optional<media_image> &image) {
    if (!image) return {{"asset",nullptr},{"image",nullptr}};
    return {{"asset",image->credit},{"mime_type",image->mime},{"image",media_base64(image->bytes)}};
  }

  inline std::string automatic_review(const std::string &role, const std::optional<media_image> &image) {
    // A manual override can conceal a changed fallback from the ordinary manifest revision.
    return digest(json::array({role, image ? image->credit : json(nullptr), image ? digest(image->bytes) : ""}).dump());
  }

  // Keep the selected bytes at a standard Artwork Studio override filename. The
  // atomic rename is the commit point. Both receipts are written first, so an
  // interrupted replacement still describes whichever file reached the reader.
  inline void write_media_role(const fs::path &appdata, const std::string &uuid, game_artwork::kind_e kind,
                               const std::optional<media_image> &image, bool automatic = false) {
    const auto destination = automatic ? game_artwork::source_e::catalog : game_artwork::source_e::override;
    const auto dir = media_directory(appdata, uuid, true);
    const std::string role(game_artwork::kind_name(kind));
    const auto extension = image && image->mime == "image/jpeg" ? ".jpg" : image && image->mime == "image/webp" ? ".webp" : ".png";
    auto canonical = *game_artwork::cache_asset_path(appdata,uuid,kind,destination,extension);
    std::vector<fs::path> existing;
    for (const auto ext : {".jpeg",".jpg",".png",".webp"}) {
      const auto file = *game_artwork::cache_asset_path(appdata,uuid,kind,destination,ext);
      const auto type = fs::symlink_status(file).type();
      if (type == fs::file_type::not_found) continue;
      require(type == fs::file_type::regular, "Unsafe saved artwork file");
      existing.push_back(file);
    }
    const auto live = existing.empty() ? canonical : existing.front();
    const auto receipt = media_credit_path(dir, role, automatic);
    require(fs::symlink_status(receipt).type() == fs::file_type::not_found ||
            fs::is_regular_file(fs::symlink_status(receipt)), "Unsafe saved artwork credit");
    unsigned char random[16];
    require(RAND_bytes(random,sizeof(random)) == 1, "Cannot stage artwork");
    const auto stage = dir / (".media-stage-" + hex(random,sizeof(random)));
    require(fs::create_directory(stage), "Cannot stage artwork");
    std::vector<fs::path> moved;
    try {
      // Hide any nonwinning legacy extension first; the currently displayed
      // file stays in place until the single-role commit.
      for (size_t i=1; i<existing.size(); ++i) {
        fs::rename(existing[i],stage / existing[i].filename());
        moved.push_back(existing[i]);
      }
      if (!image) {
        require(!existing.empty() && fs::remove(live), "No manual image to reset");
      } else {
        const auto incoming = stage / "incoming.png";
        atomic_write(incoming, image->bytes);
        json records = json::array();
        if (!existing.empty()) {
          const game_artwork::asset_t old {kind,destination,live,{}};
          auto prior = saved_media_credit(dir,old);
          if (!prior.is_null()) records.push_back(std::move(prior));
        }
        records.push_back({{"file",media_file_identity(incoming,image->bytes)},{"credit",image->credit}});
        atomic_write(receipt,records.dump());
        fs::rename(incoming,live);
      }
    } catch (...) {
      for (const auto &file : moved) fs::rename(stage / file.filename(),file);
      std::error_code ec; fs::remove_all(stage,ec);
      throw;
    }
    std::error_code ec;
    if (!image) fs::remove(receipt,ec);
    else if (live != canonical) {
      // Readers sniff the actual MIME. A filesystem refusing this tidy-up
      // can still serve the just-committed image and its matching receipt.
      fs::rename(live,canonical,ec);
    }
    fs::remove_all(stage,ec);
    if (!automatic) autofill::notify();
  }

  inline json match_options(const state &s, const std::string &uuid) {
    auto rows = json::array();
    for (const auto &id : s.order) {
      const auto &p = s.packages.at(id);
      if (!p.active() || p.records.empty()) continue;
      json records = json::array();
      for (const auto &[key, rec] : p.records) records.push_back({{"id", key}, {"title", rec.title}});
      rows.push_back({{"id", id}, {"name", p.info.at("name")}, {"digest",p.info.at("digest")},
                      {"records", records}, {"selected", correction(s, uuid, id)}});
    }
    return rows;
  }
}  // namespace library_catalog
