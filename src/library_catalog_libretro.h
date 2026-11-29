// Player-initiated, exact system/release imports from Libretro's official data.
#pragma once
#include "library_catalog_art_import.h"
#include "library_catalog_libretro_rdb.h"
#include <functional>
#include <future>

namespace library_catalog::libretro {
  struct system { const char *id, *title; bool box_art = true; };
  inline constexpr system systems[] = {
    {"dos", "DOS"}, {"amiga", "Commodore - Amiga"}, {"atari2600", "Atari - 2600"},
    {"gb", "Nintendo - Game Boy"}, {"gbc", "Nintendo - Game Boy Color"}, {"gba", "Nintendo - Game Boy Advance"},
    {"gc", "Nintendo - GameCube"}, {"nes", "Nintendo - Nintendo Entertainment System"},
    {"n64", "Nintendo - Nintendo 64"}, {"switch", "Nintendo - Nintendo Switch", false},
    {"snes", "Nintendo - Super Nintendo Entertainment System"}, {"wii", "Nintendo - Wii"}, {"wiiu", "Nintendo - Wii U"},
    {"genesis", "Sega - Mega Drive - Genesis"}, {"psx", "Sony - PlayStation"}, {"ps2", "Sony - PlayStation 2"},
    {"psp", "Sony - PlayStation Portable"}
  };
  inline const system *find_system(std::string_view id) {
    for (const auto &item : systems) if (id == item.id) return &item;
    return nullptr;
  }
  inline json options(const json &row) {
    json result = {{"systems", json::array()}};
    for (const auto &s : systems) result["systems"].push_back({{"id",s.id},{"name",s.title}});
    const auto rom = row.find("catalog-rom");
    if (field_text(row, "catalog-source-id") == "rom-folders" && rom != row.end() && rom->is_object()) {
      const auto id = field_text(*rom, "system"), name = field_text(*rom, "edition");
      if (find_system(id) && contract::display_text(name, 240))
        result["suggested"] = {{"system",id},{"edition",name}};
    }
    return result;
  }
  inline std::string segment(std::string_view text) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : text) {
      if (contract::alnum(c) || c == '-' || c == '_' || c == '.' || c == '~') result.push_back(c);
      else { result.push_back('%'); result.push_back(hex[c >> 4]); result.push_back(hex[c & 15]); }
    }
    return result;
  }
  constexpr std::string_view raw_origin = "https://raw.githubusercontent.com/";
  inline std::string data_path(const system &s, bool page) {
    return (page ? "https://github.com/libretro/libretro-database/blob/master/rdb/" :
                   "https://raw.githubusercontent.com/libretro/libretro-database/master/rdb/") + segment(s.title) + ".rdb";
  }
  inline std::string thumbnails(const system &s, bool page) {
    std::string repository(s.title);
    std::replace(repository.begin(), repository.end(), ' ', '_');
    return (page ? "https://github.com/libretro-thumbnails/" : "https://raw.githubusercontent.com/libretro-thumbnails/") +
      repository + (page ? "/blob/master/Named_Boxarts/" : "/master/Named_Boxarts/");
  }
  inline bool upstream_url(const std::string &url) {
    if (!url.starts_with(raw_origin) || url.size() > 2048 || url.find_first_of("?#\\") != url.npos) return false;
    for (const auto &s : systems) {
      if (url == data_path(s, false)) return true;
      const auto base = thumbnails(s, false);
      if (s.box_art && url.starts_with(base) && url.ends_with(".png")) {
        const auto leaf = std::string_view(url).substr(base.size());
        return leaf.size() > 4 && leaf.find('/') == leaf.npos &&
               leaf.find("%2F") == leaf.npos && leaf.find("%5C") == leaf.npos;
      }
    }
    return false;
  }
  using fetch = std::function<std::string(const std::string &,size_t)>;
  struct edition {
    std::string system_id, title, database_digest;
    json fields;
    bool has_box_path;
  };
  struct database { std::string bytes, sha256; };
  inline database read_database(const fetch &get,const system &s) {
    auto raw = get(data_path(s,false),rdb::max_bytes);
    require(raw.size() <= rdb::max_bytes, rdb::invalid);
    auto sha = digest(raw);
    return {std::move(raw),std::move(sha)};
  }
  inline edition lookup(const database &db, const system &s, const std::string &name) {
    require(contract::display_text(name,240),"Enter the full release name.");
    auto found = rdb::exact(db.bytes,name);
    found.values["platform"] = s.title;
    return {s.id,name,db.sha256,std::move(found.values),s.box_art && found.unique_box};
  }
  inline edition lookup(const fetch &get, const std::string &id, const std::string &name) {
    const auto *s = find_system(id);
    require(s && contract::display_text(name, 240), "Choose a supported system and enter the full release name.");
    return lookup(read_database(get,*s),*s,name);
  }

  // Share one verified, bounded upstream response among the selected games in this review.
  class review_databases {
    using clock = std::chrono::steady_clock;
    using result = std::shared_ptr<const database>;
    struct entry { std::string key; clock::time_point until; std::shared_future<result> ready; uint64_t request; };
    std::mutex mutex;
    std::deque<entry> entries;
    uint64_t sequence=0;
   public:
    result get(const std::string &review, const system &s, const fetch &fetch_database) {
      const auto key = review + "/" + s.id;
      std::promise<result> load;
      uint64_t request=0;
      std::shared_future<result> ready;
      {
        std::lock_guard lock(mutex);
        const auto now = clock::now();
        std::erase_if(entries,[&](const auto &e){ return e.until <= now; });
        const auto it = std::find_if(entries.begin(),entries.end(),[&](const auto &e){ return e.key == key; });
        if (it != entries.end()) ready = it->ready;
        else {
          if (entries.size() >= 4) entries.pop_front();
          request=++sequence;
          entries.push_back({key,now + std::chrono::minutes(15),load.get_future().share(),request});
        }
      }
      if (ready.valid()) return ready.get();
      try {
        auto db = std::make_shared<database>(read_database(fetch_database,s));
        load.set_value(db);
        return db;
      } catch (...) {
        load.set_exception(std::current_exception());
        std::lock_guard lock(mutex);
        std::erase_if(entries,[&](const auto &e){ return e.request == request; });
        throw;
      }
    }
  };
  inline std::string box_path(const system &s, const std::string &name, bool page) {
    return thumbnails(s, page) + segment(rdb::box_name(name)) + ".png";
  }
  inline json details(const edition &entry) {
    const auto &s = *find_system(entry.system_id);
    json result = {{"title",entry.title},{"system_name",s.title},{"fields",entry.fields},{"images",json::array()},
                   {"source_url",data_path(s,true)}};
    if (entry.has_box_path) {
      result["images"].push_back({{"role","poster"},{"title","Box Art (Check Availability)"},
                                  {"source_url",box_path(s,entry.title,true)}});
    } else result["media_status"] = "This system or edition has no unambiguous box-art source. Its game details are available.";
    return result;
  }
  inline art_import::proposal choose(const fetch &get, const art_import::scope &ctx, const edition &entry, const json &body) {
    require(ctx.provider == "libretro-artwork", "Choose the Libretro source.");
    const auto &s = *find_system(entry.system_id);
    const auto match = std::string(s.title) + " · " + entry.title;
    art_import::proposal out;
    require(body.contains("field") != body.contains("image_index"), "Choose one Libretro field or box image.");
    if (body.contains("field")) {
      out.field = label(body.at("field"),32);
      require(entry.fields.contains(out.field), "This edition did not provide that field.");
      out.value = art_import::field_value(out.field,entry.fields.at(out.field));
      out.credit = art_import::credit(ctx,match,"Libretro Database contributors · " + match + " · CC BY-SA 4.0");
      out.credit["source_url"] = data_path(s,true);
      out.credit["license_name"] = "CC BY-SA 4.0";
      out.credit["license_url"] = "https://creativecommons.org/licenses/by-sa/4.0/";
      out.credit["database_sha256"] = entry.database_digest;
      return out;
    }
    require(entry.has_box_path && body.at("image_index").is_number_integer() && body.at("image_index") == 0,
            "No box art was identified for this exact edition.");
    art_import::available_role(ctx,"poster");
    out.role = "poster";
    out.bytes = get(box_path(s,entry.title,false), max_package);
    require(out.bytes.size() <= max_package, "This box art is too large to import.");
    validate_png(out.bytes);
    out.mime = "image/png";
    out.credit = art_import::credit(ctx,match,"Original box art · Libretro Thumbnails · " + match);
    out.credit["source_url"] = box_path(s,entry.title,true);
    out.credit["image_digest"] = digest(out.bytes);
    return out;
  }
}
