// Explicit imports for exactly one visible saved game. Caller holds the Library
// lock and rechecks the catalog and artwork revisions before publishing a choice.
#pragma once
#include "library_catalog_artwork.h"
#include <chrono>
#include <deque>

namespace library_catalog::art_import {
  inline const std::map<std::string, std::string> columns {
    {"description","catalog-description"},{"developer","catalog-developer"},{"publisher","catalog-publisher"},
    {"genres","genres"},{"players","catalog-players"},{"region","catalog-region"},{"platform","catalog-platform"}
  };
  inline json fields(const json &row) {
    json result=json::object();
    for (const auto &[name,column] : columns) if (row.contains(column)) result[name]=row.at(column);
    return result;
  }
  inline json field_credits(const json &row) {
    json result=json::object();
    if (const auto it=row.find("catalog-info-credits"); it!=row.end() && it->is_object())
      for (const auto &[name,column]:columns) {
        const auto receipt=it->find(name);
        if (receipt!=it->end() && receipt->is_object() && receipt->contains("value") &&
            row.contains(column) && receipt->at("value")==row.at(column)) result[name]=*receipt;
      }
    return result;
  }
  // LaunchBox only fills gaps. An explicitly cleared detail stays empty through later reviews.
  inline bool blank_detail(const json &v) {
    return v.is_null() || (v.is_string() && v.get_ref<const std::string &>().find_first_not_of(" \t\r\n") == std::string::npos) ||
           (v.is_array() && v.empty());
  }
  inline bool launchbox_field_open(const json &row, const std::string &field) {
    const auto &column = columns.at(field);
    const auto cleared = row.find("catalog-cleared-details");
    return (!row.contains(column) || blank_detail(row.at(column))) &&
           (cleared == row.end() || !cleared->contains(field));
  }
  // Older editors may omit fields they do not display. Keep the saved value
  // and its host-issued credit unless the player actually edits that field.
  inline void preserve_on_edit(json &input, const json &saved_apps) {
    input.erase("catalog-info-credits");
    input.erase("catalog-cleared-details");
    const auto id = field_text(input, "uuid");
    if (id.empty()) return;
    const auto previous = std::find_if(saved_apps.begin(), saved_apps.end(), [&](const json &row) {
      return field_text(row, "uuid") == id;
    });
    if (previous == saved_apps.end()) return;
    for (const auto &[field,column] : columns) {
      const bool previously_cleared = previous->contains("catalog-cleared-details") && previous->at("catalog-cleared-details").contains(field);
      const bool had_value = previous->contains(column) && !blank_detail(previous->at(column));
      if ((previously_cleared && !input.contains(column)) ||
          ((previously_cleared || had_value) && input.contains(column) && blank_detail(input.at(column))))
        input["catalog-cleared-details"][field] = true;
    }
    const auto credits = field_credits(*previous);
    for (const auto &[field, receipt] : credits.items()) {
      const auto &column = columns.at(field);
      if (!input.contains(column)) input[column] = previous->at(column);
      if (input.at(column) == receipt.at("value")) input["catalog-info-credits"][field] = receipt;
    }
  }
  inline bool protected_role(const json &assets,const std::string &role) {
    const auto asset=assets.find(role);
    if (asset==assets.end() || field_text(*asset,"selection")=="automatic") return false;
    const auto source=field_text(*asset,"source");
    return source=="override" || source=="host" || (source=="local" && !asset->contains("provider_id"));
  }
  inline bool configured_poster(const json &row, const std::string &default_path = {}) {
    const auto path = field_text(row,"image-path");
    return !path.empty() && fs::path(path).lexically_normal() != "box.png" &&
      (default_path.empty() || fs::path(path).lexically_normal() != fs::path(default_path).lexically_normal());
  }
  inline json status(const state &s,const json &row,const media_view &view,const std::string &default_path = {}) {
    auto providers=json::array(), protected_roles=json::array();
    if (view.lookup && s.error.empty()) for (const auto &id:s.order) {
      const auto &p=s.packages.at(id);
      if (p.active() && p.info.contains("import_source")) providers.push_back({
        {"id",id},{"name",p.info.at("name")},{"digest",p.info.at("digest")},{"roles",p.info.at("roles")}});
    }
    for (const auto role:{"poster","hero","logo"})
      if (protected_role(view.manifest.at("assets"),role) ||
          (std::string_view(role)=="poster" && configured_poster(row,default_path))) protected_roles.push_back(role);
    auto filled_roles = json::array(), role_digests=json::object();
    for (const auto &[role,asset] : view.manifest.at("assets").items()) {
      filled_roles.push_back(role);
      if (asset.contains("image_digest")) role_digests[role]=asset.at("image_digest");
    }
    return {{"providers",providers},{"filled_roles",filled_roles},{"role_digests",role_digests},{"fields",fields(row)},{"credits",field_credits(row)},{"cleared_fields",row.value("catalog-cleared-details",json::object())},{"protected_roles",protected_roles},
      {"revision",s.revision},{"media_revision",view.revision},{"row_revision",digest(row.dump())},{"lookup",view.lookup}};
  }
  struct scope {
    std::string fingerprint, provider, name, version, package_digest;
    json protected_roles;
    std::string source_generation;
  };
  inline scope authorize(const json &body,const state &s,const json &row,const media_view &view,const fs::path &profile,const std::string &default_path = {}) {
    const auto info=status(s,row,view,default_path);
    const auto uuid=label(body.at("uuid"),64);
    require(game_artwork::is_valid_uuid(uuid) && field_text(row,"uuid")==uuid && s.visible(row), "This game is no longer available.");
    const auto id=label(body.at("provider"),64);
    auto p=s.packages.find(id);
    require(view.lookup && s.error.empty() && p!=s.packages.end() && p->second.active() && p->second.info.contains("import_source"),
            "Access is off. Connect this source in the Marketplace and enable artwork lookup for the game.");
    require(body.at("package_digest")==p->second.info.at("digest") && body.at("revision")==s.revision &&
      body.at("media_revision")==view.revision && body.at("row_revision")==info.at("row_revision"),
      "The game, artwork or source access changed. Open the preview again.");
    const auto generation=digest(json::array({profile.string(),uuid,id,s.revision,p->second.info.at("digest")}).dump());
    return {digest(json::array({generation,view.revision,info.at("row_revision")}).dump()), id,
      p->second.info.at("name"),p->second.info.at("version"),p->second.info.at("digest"),info.at("protected_roles"),generation};
  }
  inline json field_value(const std::string &field,const json &value) {
    require(columns.contains(field),"This field cannot be imported.");
    if (field=="genres") {
      require(value.is_array() && !value.empty() && value.size()<=20,"Choose at most 20 genres.");
      for (const auto &v:value) require(v.is_string() && contract::display_text(v.get_ref<const std::string&>(),80),"The genre is too long or empty.");
    } else {
      const size_t limit=field=="description"?2800:field=="players"?40:field=="developer"||field=="publisher"?240:80;
      require(value.is_string() && contract::display_text(value.get_ref<const std::string&>(),limit),"This value is empty or too long.");
    }
    return value;
  }
  struct proposal {
    std::string field,role,mime,bytes;
    json value=nullptr, credit=json::object();
  };
  struct record {
    std::string id,title;
    json fields=json::object(), images=json::array();
    std::string media_status;
  };
  template<class Value, size_t slots = 16>
  class reviews {
    using clock=std::chrono::steady_clock;
    struct item {std::string token,scope; clock::time_point end; Value value;};
    std::mutex mutex;
    std::deque<item> items;
   public:
    std::string add(const std::string &fingerprint,Value value) {
      unsigned char random[24];
      require(RAND_bytes(random,sizeof(random))==1,"Could not prepare a review.");
      const auto token=hex(random,sizeof(random));
      std::lock_guard lock(mutex);
      const auto now=clock::now();
      while (!items.empty() && (items.size()>=slots || items.front().end<=now)) items.pop_front();
      items.push_back({token,fingerprint,now+std::chrono::minutes(10),std::move(value)});
      return token;
    }
    Value get(const std::string &fingerprint,const json &key) {
      const auto token=label(key,48);
      std::lock_guard lock(mutex);
      for (const auto &item:items) if (item.token==token && item.scope==fingerprint && item.end>clock::now()) return item.value;
      throw std::invalid_argument("This preview expired or belongs to another game. Review it again.");
    }
  };
  inline json credit(const scope &ctx,const std::string &record,const std::string &text) {
    return {{"selection","import"},{"provider_id",ctx.provider},{"provider_name",ctx.name},
      {"provider_version",ctx.version},{"package_digest",ctx.package_digest},{"match",record},{"credit",text}};
  }
  inline void available_role(const scope &ctx,const std::string &role) {
    const bool supported = ctx.provider == "libretro-artwork" ? role == "poster" :
      role == "hero" || role == "logo" || (role == "poster" && (ctx.provider == "es-de-library" || ctx.provider == "launchbox-library"));
    require(supported,"Unsupported image role.");
    require(std::find(ctx.protected_roles.begin(),ctx.protected_roles.end(),role)==ctx.protected_roles.end(),
            "This role already has player-chosen artwork. Its image was kept.");
  }
  inline proposal local_choice(const scope &ctx,const json &body) {
    require(ctx.provider=="es-de-library","Choose the local gamelist source.");
    const auto title=label(body.at("record_title"),240), record=label(body.at("record_id"),64);
    require(contract::display_text(title,240) && valid_digest(record),"Choose a game from the selected gamelist.");
    proposal out;
    out.credit=credit(ctx,record,"Player-selected gamelist · "+title);
    if (body.contains("field")) {
      require(!body.contains("role") && !body.contains("image"),"Choose one field or image.");
      out.field=label(body.at("field"),32);out.value=field_value(out.field,body.at("value"));
    } else {
      out.role=label(body.at("role"),16);available_role(ctx,out.role);
      out.bytes=decode64(body.at("image").get<std::string>(),max_package);
      validate_png(out.bytes);out.mime="image/png";out.credit["image_digest"]=digest(out.bytes);
    }
    return out;
  }
  inline json preview(const proposal &p,const std::string &token) {
    json response={{"review",token},{"credit",p.credit}};
    if (!p.field.empty()) {response["field"]=p.field;response["value"]=p.value;}
    else {response["role"]=p.role;response["image"]=media_base64(p.bytes);response["mime_type"]=p.mime;}
    return response;
  }
  inline void save_field(json &row,const proposal &p) {
    const auto value=field_value(p.field,p.value);
    auto &credits=row["catalog-info-credits"];
    require(credits.is_null() || credits.is_object(),"Saved game credits need attention before importing.");
    if (auto it = row.find("catalog-cleared-details"); it != row.end() && it->is_object()) {
      it->erase(p.field);
      if (it->empty()) row.erase(it);
    }
    row[columns.at(p.field)]=value;
    credits[p.field]=p.credit; credits[p.field]["value"]=value;
  }
}
