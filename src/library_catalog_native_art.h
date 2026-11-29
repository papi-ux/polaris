// Local publisher artwork for an explicitly imported launcher record. Library reads never scan the launcher.
#pragma once

#include "library_catalog_artwork.h"
#include "library_catalog_discovery.h"

namespace library_catalog::native_art {
#ifdef __linux__
  using kind = game_artwork::kind_e;
  struct input {
    fs::path path;
    std::string asset;
    bool content_addressed_icon = false;
    std::shared_ptr<catalog_fd> grid;
  };

  inline bool sha1_name(std::string_view name) {
    return name.size() == 40 && name.find_first_not_of("0123456789abcdef") == name.npos;
  }

  // A JPEG SOF gives its original dimensions without decoding the image. Also require a scan and
  // the terminal marker; a bad cache entry is an optional miss and must not fail a game import.
  inline std::pair<unsigned,unsigned> jpeg_size(const std::string &bytes) {
    if (!bytes.starts_with("\xff\xd8\xff") || !bytes.ends_with("\xff\xd9")) return {};
    const auto u8 = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
    const auto u16 = [&](size_t i) -> unsigned { return u8(i)*256u + u8(i+1); };
    unsigned width = 0, height = 0;
    size_t pos = 2;
    while (pos + 4 <= bytes.size() && u8(pos) == 0xff) {
      while (pos < bytes.size() && u8(pos) == 0xff) ++pos;
      if (pos + 3 > bytes.size()) break;
      const auto marker = u8(pos++);
      const auto length = u16(pos);
      if (length < 2 || length > bytes.size() - pos) break;
      if (marker == 0xda) {
        if (width && height && width <= 8192 && height <= 8192 && pos + length < bytes.size()-2) return {width,height};
        break;
      }
      if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
        if (length < 11) break;
        height = u16(pos+3);
        width = u16(pos+5);
      }
      pos += length;
    }
    return {};
  }

  inline bool matches_icon_name(const input &file, const std::string &bytes) {
    unsigned length = 0;
    unsigned char hash[EVP_MAX_MD_SIZE];
    // Steam's per-app community icon is a SHA-1-named 32px JPEG. SHA-1 is only its
    // native filename convention. Persisted media receipts use SHA-256.
    return jpeg_size(bytes) == std::pair{32u,32u} &&
           EVP_Digest(bytes.data(),bytes.size(),hash,&length,EVP_sha1(),nullptr) == 1 &&
           hex(hash,length) == file.path.stem().string();
  }

  using candidates = std::map<kind,std::vector<input>>;
  inline candidates steam_files(const fs::path &installation, const std::string &appid) {
    if (!game_artwork::is_valid_steam_appid(appid)) return {};
    const fs::path root = installation/"appcache/librarycache"/appid;
    std::vector<std::string> entries;
    try { entries = catalog_directory_names(root,96); } catch (const std::exception &) { return {}; }
    const std::map<std::string,kind> filenames {
      {"library_600x900.jpg",kind::poster},{"library_capsule.jpg",kind::poster},
      {"library_hero.jpg",kind::hero},{"logo.png",kind::logo},{"library_logo.png",kind::logo}
    };
    candidates found;
    const auto add_named = [&](const std::string &name, const fs::path &parent) {
      const auto it=filenames.find(name);
      if (it != filenames.end()) {
        auto relative=parent/name;
        found[it->second].push_back({root/relative,relative.generic_string()});
      }
    };
    for (const auto &name : entries) {
      add_named(name,{});
      if (name.ends_with(".jpg") && sha1_name(std::string_view(name).substr(0,name.size()-4)))
        found[kind::icon].push_back({root/name,name,true});
      if (!sha1_name(name)) continue;
      try {
        for (const auto &child : catalog_directory_names(root/name,32)) add_named(child,name);
      } catch (const std::exception &) {}
    }
    return found;
  }

  // Read only the exact app ID and documented role suffix. A wide grid uses the
  // bare ID; _icon belongs to non-Steam shortcuts. Neither supplies a Steam poster.
  inline candidates steam_grid_files(const fs::path &home, const package &source, const std::string &installation,
                                     const std::string &appid, const source_observer &observe) {
    if (!game_artwork::is_valid_steam_appid(appid)) return {};
    const auto grid = approved_steam_art_grid(home,source,installation,observe);
    if (!grid) return {};
    const auto path = steam_installation_path(home,installation)/"userdata"/source.steam_account->number/"config/grid";
    candidates result;
    for (const auto &[role,suffix] : std::map<kind,std::string>{{kind::poster,"p"},{kind::hero,"_hero"},{kind::logo,"_logo"}}) {
      for (const auto *ext : {".png",".jpg",".jpeg"}) {
        const auto filename = appid+suffix+ext;
        result[role].push_back({path/filename,"grid/"+filename,false,grid});
      }
    }
    return result;
  }

  inline candidates lutris_files(const fs::path &home, const json &app) {
    const auto slug = field_text(app,"lutris-slug"), install = field_text(app,"lutris-install");
    if (!game_library::is_lutris_slug_safe(slug) || (install != "native" && install != "flatpak")) return {};
    const auto data = install == "native" ? source_xdg_root(home,"XDG_DATA_HOME",".local/share") : home/".var/app/net.lutris.Lutris/data";
    const fs::path poster = fs::path("lutris/coverart")/(slug + ".jpg");
    const fs::path icon = fs::path("icons/hicolor/128x128/apps")/("lutris_" + slug + ".png");
    return {{kind::poster,{{data/poster,poster.generic_string()}}},{kind::icon,{{data/icon,icon.generic_string()}}}};
  }

  inline std::optional<media_image> read_role(const std::vector<input> &options, const package &source,
      const std::string &record, size_t &budget, const source_observer &observe) {
    std::optional<media_image> selected;
    for (const auto &file : options) {
      if (!budget) return {};
      std::string bytes, mime;
      try {
        if (observe) observe(file.path);
        catalog_fd fd{file.grid ? ::openat(file.grid->fd,file.path.filename().c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC)
                                : open_catalog_path(file.path,false)};
        if (fd.fd < 0) continue;
        bytes = read_catalog_descriptor(fd.fd,(std::min)(budget,size_t{8*1024*1024}));
        budget -= bytes.size();
        if (file.path.extension() == ".png") { validate_png(bytes); mime = "image/png"; }
        else {
          if (!jpeg_size(bytes).first || (file.content_addressed_icon && !matches_icon_name(file,bytes))) continue;
          mime = "image/jpeg";
        }
      } catch (const std::exception &) { continue; }
      if (selected) {
        if (selected->bytes != bytes) return {};  // Several publisher editions coexist. No guess.
        continue;
      }
      json credit = {{"selection","automatic"},{"provider_id",source.store},{"provider_name",source.info.at("name")},
                     {"provider_version",source.info.at("version")},{"package_digest",source.info.at("digest")},
                     {"match",record},{"provider_asset_id",file.asset},{"image_digest",digest(bytes)},
                     {"credit",file.grid ? "Steam custom artwork" : source.store == "steam" ? "Steam publisher artwork" : "Local Lutris artwork"}};
      selected = media_image{std::move(bytes),std::move(mime),std::move(credit)};
    }
    return selected;
  }
#endif

  // Called after a durable game import or an explicit refresh of an existing saved row. Missing,
  // unreadable or conflicting role images never undo an otherwise successful import.
  inline json copy_for_import(const state &policy, const json &app, const reviewed_art_homes &homes,
                              const fs::path &appdata, size_t &budget, const source_observer &observe = {}, bool refresh = false) {
    json copied = json::array();
#ifdef __linux__
    const auto id=field_text(app,"catalog-source-id"), record=field_text(app,"catalog-record-id"), uuid=field_text(app,"uuid");
    const auto location = homes.find(record);
    const auto p = policy.packages.find(id);
    if (location == homes.end() || p == policy.packages.end() || !p->second.active() ||
        !p->second.info.contains("native_artwork") || !game_artwork::is_valid_uuid(uuid) || !budget) return copied;
    try {
      auto lock=game_artwork::acquire_artwork_cache_write_lock();
      if (!game_artwork::automatic_artwork_lookup_enabled(appdata,uuid)) return copied;
      const auto appid = field_text(app,"steam-appid");
      const auto route = app.value("catalog-launch",json::object());
      const auto installation = route.value("installation",std::string("native"));
      if (id == "steam" && (!game_artwork::is_valid_steam_appid(appid) || record != "steam:"+appid ||
          (installation != "native" && installation != "flatpak"))) return copied;
      const auto &home = location->second;
      const auto files = id == "steam" ? steam_files(steam_installation_path(home,installation),appid) : lutris_files(home,app);
      const auto custom = id == "steam" ? steam_grid_files(home,p->second,installation,appid,observe) : candidates{};
      for (const auto role : {kind::poster,kind::hero,kind::logo,kind::icon}) {
        const auto existing = game_artwork::find_cached_asset(appdata,uuid,role);
        if (existing && (!refresh || existing->source != game_artwork::source_e::catalog)) continue;
        json prior_credit;
        if (existing) {
          try {
            const auto receipt = saved_media_credit(game_artwork::cache_root(appdata)/uuid,*existing);
            if (!receipt.is_object() || !receipt.contains("credit")) continue;
            prior_credit = receipt.at("credit");
            if (field_text(prior_credit,"selection") != "automatic" || field_text(prior_credit,"provider_id") != "steam" ||
                field_text(prior_credit,"match") != record ||
                field_text(prior_credit,"image_digest") != field_text(receipt.at("file"),"sha256")) continue;
          } catch (const std::exception &) { continue; }
        }
        if (role == kind::poster) {
          const auto image = field_text(app,"image-path");
          if (!image.empty() && image != "box.png") continue;
        }
        try {
          std::optional<media_image> chosen;
          if (const auto it = custom.find(role); it != custom.end())
            chosen = read_role(it->second,p->second,record,budget,observe);
          if (!chosen && !existing) {
            if (const auto it = files.find(role); it != files.end())
              chosen = read_role(it->second,p->second,record,budget,observe);
          }
          if (!chosen) continue;
          if (existing && field_text(prior_credit,"image_digest") == field_text(chosen->credit,"image_digest") &&
              field_text(prior_credit,"provider_asset_id") == field_text(chosen->credit,"provider_asset_id")) continue;
          write_media_role(appdata,uuid,role,chosen,true);
          copied.push_back(game_artwork::kind_name(role));
        } catch (const std::exception &) {}
      }
    } catch (const std::exception &) {}
#endif
    return copied;
  }

  inline constexpr size_t import_byte_budget = 64 * 1024 * 1024;

#ifdef __linux__
  // Refresh never makes a Library entry, relinks a launch target or considers a title match.
  template<class Homes>
  json saved_steam_art(const state &policy,const json &body,const json &apps,Homes homes,
                      const fs::path &appdata,const source_observer &observe) {
    const auto p = policy.packages.find("steam");
    require(field_text(body,"id") == "steam" && policy.error.empty() && p != policy.packages.end() &&
            p->second.active() && p->second.info.contains("steam_account_artwork") && p->second.steam_account,
            "Choose and allow a Steam artwork account first.");
    const auto &install = p->second.steam_account->installation;
    const auto eligible = [&](const json &app) {
      const auto appid = field_text(app,"steam-appid");
      return field_text(app,"catalog-source-id") == "steam" && game_artwork::is_valid_uuid(field_text(app,"uuid")) &&
             game_artwork::is_valid_steam_appid(appid) && field_text(app,"catalog-record-id") == "steam:"+appid &&
             app.value("catalog-launch",json::object()).value("installation",std::string("native")) == install && policy.visible(app);
    };
    if (body.at("action") == "steam-art-saved-games") {
      only_keys(body,{"action","id"});
      json rows = json::array();
      for (const auto &app : apps) if (eligible(app))
        rows.push_back({{"uuid",app.at("uuid")},{"name",app.at("name")},{"appid",app.at("steam-appid")}});
      return {{"revision",policy.revision},{"games",std::move(rows)}};
    }
    only_keys(body,{"action","id","revision","uuid"});
    require(body.at("revision") == policy.revision, "Steam access changed. Review the saved games again.");
    const auto uuid = field_text(body,"uuid");
    require(game_artwork::is_valid_uuid(uuid), "Choose a saved Steam game.");
    const auto app = std::find_if(apps.begin(),apps.end(),[&](const auto &g){return field_text(g,"uuid")==uuid;});
    require(app != apps.end() && eligible(*app), "This saved game is no longer available from that installation.");
    reviewed_art_homes locations;
    const auto scanned = discover_sources(policy,apps,homes,observe,{"steam"},nullptr,&locations);
    const auto appid = field_text(*app,"steam-appid");
    const auto &games = scanned.at("steam_games");
    require(std::any_of(games.begin(),games.end(),[&](const auto &g) {
      return field_text(g,"appid") == appid && field_text(g,"install") == install;
    }), "The game's Steam installation is offline or the game is no longer installed.");
    size_t budget = import_byte_budget;
    return {{"revision",policy.revision},{"uuid",uuid},{"roles",copy_for_import(policy,*app,locations,appdata,budget,observe,true)}};
  }
#endif
} // namespace library_catalog::native_art
