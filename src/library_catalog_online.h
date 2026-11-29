// Optional, player-initiated online artwork. The package can name a built-in
// capability but cannot supply transport, endpoints, credentials or launch code.
#pragma once

#include "game_artwork_manual.h"
#include "library_catalog_api.h"

#include <chrono>
#include <deque>

namespace library_catalog::online {
  namespace providers = game_artwork::providers;
  namespace manual = game_artwork::manual;

  inline bool handles(const json &request) {
    const auto action = field_text(request,"action");
    return action == "media-set-search" || action == "media-set-apply" || action == "media-search" || action == "media-choices" ||
           ((action == "media-preview" || action == "media-save") && field_text(request,"choice") == "online");
  }

  struct binding {
    std::string profile, uuid, role, package_id, package_digest, media_revision;
    uint64_t revision;
    bool operator==(const binding &) const = default;
  };

  struct context {
    binding scope;
    std::string title, provider_name, version;
    game_artwork::kind_e kind;
    std::vector<std::string> roles;
    std::set<std::string> occupied;
  };

  // Called with the library inventory and artwork read/write locks, always
  // released before the transport is invoked. The same check guards commit.
  inline context authorize(const state &s, const json &body, const fs::path &appdata, const fs::path &profile,
                           const std::optional<library_entry> &game) {
    const auto uuid = label(body.at("uuid"),64);
    require(game_artwork::is_valid_uuid(uuid) && game && game->uuid == uuid && s.visible_uuid(uuid), "Game is hidden or unavailable");
    const auto action = field_text(body,"action");
    const bool whole = action == "media-set-search" || action == "media-set-apply";
    require(!whole || !game->utility, "Choose a saved game for an artwork set.");
    const auto role = whole ? std::string{"set"} : label(body.at("role"),16);
    const auto kind = whole ? std::optional{game_artwork::kind_e::poster} : game_artwork::parse_kind(role);
    require(kind.has_value(), "Unsupported artwork role");
    const auto id = label(body.at("provider"),64);
    const auto installed = s.packages.find(id);
    require(installed != s.packages.end() && installed->second.active() &&
            installed->second.info.value("provider","") == "steamgriddb", "SteamGridDB is disconnected or access is unavailable.");
    const auto view = read_media(appdata,s,uuid,game->name,game->utility,game->configured_posters,{},game->launcher);
    require(view.lookup,"Provider lookup is off for this game.");
    require(body.at("revision") == s.revision && body.at("media_revision") == view.revision,
            "Artwork or provider access changed. Review again.");
    const auto &info = installed->second.info;
    context ctx {{profile.string(),uuid,role,id,info.at("digest"),view.revision,s.revision},
                 game->name,info.at("name"),info.at("version"),*kind,info.at("roles").get<std::vector<std::string>>(),{}};
    require(whole || std::find(ctx.roles.begin(),ctx.roles.end(),role) != ctx.roles.end(), "This source does not offer this role.");
    if (whole) {
      for (const auto &[key, asset] : view.manifest.at("assets").items()) ctx.occupied.insert(key);
      if (game->configured_poster) ctx.occupied.insert("poster");
    }
    return ctx;
  }

  enum class stage { match, choice, reviewed };
  struct selection {
    std::string match_id, title, match_token, choice_token, image_url, artist, asset_id, image_digest, set_token;
  };

  // Short-lived, bounded metadata only. No upstream URLs cross the client boundary.
  class choices {
    using clock = std::chrono::steady_clock;
    struct item { std::string token; stage type; binding scope; selection data; clock::time_point expires; };
    std::mutex mutex_;
    std::deque<item> entries_;
   public:
    std::string publish(stage type, const binding &scope, const selection &data) {
      unsigned char raw[24];
      require(RAND_bytes(raw,sizeof(raw)) == 1, "Cannot create artwork choice");
      auto token = hex(raw,sizeof(raw));
      std::lock_guard lock(mutex_);
      const auto now = clock::now();
      while (!entries_.empty() && (entries_.size() >= 256 || entries_.front().expires <= now)) entries_.pop_front();
      entries_.push_back({token,type,scope,data,now+std::chrono::minutes(10)});
      return token;
    }
    selection get(const json &token, stage type, const binding &scope) {
      require(token.is_string() && token.get_ref<const std::string &>().size() == 48, "Artwork choice expired or belongs to another selection.");
      std::lock_guard lock(mutex_);
      const auto now = clock::now();
      for (const auto &entry : entries_) {
        if (entry.token == token.get_ref<const std::string &>() && entry.type == type && entry.scope == scope && entry.expires > now) return entry.data;
      }
      throw std::invalid_argument("Artwork choice expired or belongs to another selection.");
    }
  };

  inline bool image_origin(const std::string &url) {
    return game_artwork::is_allowed_provider_url(game_artwork::provider_e::steamgriddb,url) &&
           (url.starts_with("https://cdn.steamgriddb.com/") || url.starts_with("https://cdn2.steamgriddb.com/"));
  }

  struct result {
    json response;
    std::optional<media_image> save;
    std::vector<std::pair<game_artwork::kind_e,media_image>> set;
    bool writes_media() const { return save.has_value() || !set.empty(); }
  };

  // The caller holds the inventory lock and the appropriate artwork lock here.
  inline json finish(result &prepared, const context &start, const context &current, const state &state,
                     const library_entry &game, const fs::path &appdata, bool configured) {
    require(start.scope == current.scope && configured, "Provider access changed. Review again.");
    if (!prepared.writes_media()) return std::move(prepared.response);
    if (!prepared.set.empty()) {
      // Check the entire selected set before writing the first role.
      for (const auto &[kind, image] : prepared.set)
        require(!current.occupied.contains(std::string(game_artwork::kind_name(kind))), "An image was filled. Review this game again.");
      json saved_roles=json::array(), errors=json::array();
      for (auto &[kind, image] : prepared.set) {
        const std::string role(game_artwork::kind_name(kind));
        try {
          write_media_role(appdata,game.uuid,kind,std::move(image));
          saved_roles.push_back(role);
        } catch (const std::exception &) {
          errors.push_back({{"role",role},{"message","Could not save this image."}});
        }
      }
      const auto view=read_media(appdata,state,game.uuid,game.name,game.utility,game.configured_posters,{},game.launcher);
      return {{"media_version",1},{"media_revision",view.revision},{"saved",saved_roles},{"errors",errors}};
    }
    write_media_role(appdata,game.uuid,current.kind,prepared.save);
    const auto saved = read_media(appdata,state,game.uuid,game.name,game.utility,game.configured_posters,{},game.launcher);
    return {{"media_version",1},{"media_revision",saved.revision}};
  }

  inline media_image credited_image(const manual::cover_image_t &full, const selection &selected,
                                    const std::string &id, const std::string &package_digest,
                                    const std::string &name, const std::string &version) {
    media_image pick {std::string(full.body.begin(),full.body.end()),full.mime_type,json::object()};
    if (pick.mime == "image/png") validate_png(pick.bytes);
    pick.credit = {{"selection","provider"},{"provider_id",id},{"package_digest",package_digest},
                   {"provider_name",name},{"provider_version",version},{"credit",selected.artist.empty() ? "SteamGridDB" : selected.artist},
                   {"match",selected.title},{"image_digest",digest(pick.bytes)}};
    if (!selected.match_id.empty()) pick.credit["provider_game_id"] = selected.match_id;
    if (!selected.asset_id.empty()) pick.credit["provider_asset_id"]=selected.asset_id;
    return pick;
  }

  inline result prepare(choices &tokens, const context &ctx, const json &body, bool configured,
                        const providers::transport_t &transport, const std::function<void()> &revalidate) {
    require(configured, "SteamGridDB is not configured. Add its API key in Polaris settings, or choose a local image.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    const auto checkpoint = [&] {
      revalidate();
      require(std::chrono::steady_clock::now() < deadline,"SteamGridDB took too long. Try again.");
    };
    const auto read = [&](const providers::request_t &req, std::uintmax_t limit) {
      auto response = transport(req,limit);
      require(!response || (response->body.size() <= limit && (response->final_url.empty() || response->final_url == req.url)),
              "SteamGridDB returned an unavailable response.");
      return response;
    };
    const auto metadata = [&](const providers::request_t &request) {
      checkpoint();
      const auto resp = read(request,manual::maximum_listing_bytes);
      checkpoint();
      if (!resp || resp->status_code < 200 || resp->status_code >= 300)
        throw std::runtime_error(manual::classify_search_failure(true,resp ? std::optional<long>{resp->status_code} : std::nullopt).message);
      return std::string(resp->body.begin(),resp->body.end());
    };
    const auto image = [&](game_artwork::kind_e kind, const selection &selected, const std::string &url, std::uintmax_t limit) {
      require(image_origin(url),"Artwork image is unavailable.");
      manual::preview_t pick {{},ctx.scope.uuid,kind,{},{},0,manual::choice_source_t{selected.match_id,url}};
      // Permission, visibility and deadline exceptions must escape the per-image failure handling.
      checkpoint();
      auto fetched = manual::cover_image_for_pick(pick,[&](const auto &req,auto max) { return read(req,(std::min)(max,limit)); });
      checkpoint();
      return fetched;
    };
    const auto action = field_text(body,"action");
    if (action == "media-search" || action == "media-set-search") {
      const bool whole = action == "media-set-search";
      if (whole) only_keys(body,{"action","uuid","provider","revision","media_revision","query"});
      else only_keys(body,{"action","uuid","role","provider","revision","media_revision","query"});
      const auto query = manual::sanitize_search_query(body.value("query",ctx.title));
      require(query.has_value(), "Enter a game title to search.");
      const auto plan = providers::plan_steamgriddb_search(*query);
      require(plan.has_value(), "Enter a game title to search.");
      const auto matches = providers::parse_steamgriddb_match_candidates(*query, metadata(*plan),manual::maximum_candidate_count);
      auto rows = json::array();
      for (const auto &m : matches) {
        selection s; s.match_id=m.provider_game_id; s.title=m.title;
        json match = {{"token",tokens.publish(stage::match,ctx.scope,s)},{"title",m.title}};
        if (whole) {
          s.set_token=match.at("token");
          auto by_role=json::object();
          for (const auto &role : ctx.roles) {
            auto scope=ctx.scope;
            scope.role=role;
            by_role[role]=tokens.publish(stage::match,scope,s);
          }
          match["roles"]=std::move(by_role);
        }
        if (m.release_year) match["year"]=*m.release_year;
        rows.push_back(std::move(match));
      }
      return {{{"matches",std::move(rows)}},{}};
    }
    const auto &match = body.at("match");
    const auto chosen_match = tokens.get(match,stage::match,ctx.scope);
    if (action == "media-choices") {
      only_keys(body,{"action","uuid","role","provider","revision","media_revision","match"});
      const auto plans = providers::plan_steamgriddb_assets(std::stoull(chosen_match.match_id));
      const auto plan = std::find_if(plans.begin(),plans.end(),[&](const auto &v){return v.kind == ctx.kind;});
      require(plan != plans.end(), "Artwork role is unavailable.");
      const auto candidates = providers::parse_steamgriddb_choices(ctx.kind,metadata(*plan),manual::maximum_choice_count,true);
      auto rows = json::array();
      std::string preview_failure;
      for (const auto &candidate : candidates) {
        if (!image_origin(candidate.asset_url) || !image_origin(candidate.preview_url)) continue;
        selection s = chosen_match;
        s.match_token=match; s.image_url=candidate.asset_url; s.artist=candidate.artist; s.asset_id=candidate.asset_id;
        const auto fetched = image(ctx.kind,s,candidate.preview_url,manual::maximum_preview_bytes);
        if (!fetched.image) {
          if (fetched.failure && (fetched.failure->code == "steamgriddb_unauthorized" ||
                                  fetched.failure->code == "steamgriddb_rate_limited")) throw std::runtime_error(fetched.failure->message);
          preview_failure = fetched.failure ? fetched.failure->message : "The preview is unavailable.";
          continue;
        }
        const auto &thumb = *fetched.image;
        const std::string bytes(thumb.body.begin(), thumb.body.end());
        if (thumb.mime_type == "image/png") {
          try { validate_png(bytes); }
          catch (const std::invalid_argument &) {
            preview_failure = "The provider returned a damaged PNG.";
            continue;
          }
        }
        rows.push_back({{"token",tokens.publish(stage::choice,ctx.scope,s)},{"credit",s.artist.empty() ? "SteamGridDB" : s.artist},
          {"mime_type",thumb.mime_type},{"image",media_base64(bytes)}});
      }
      if (rows.empty() && !preview_failure.empty()) throw std::runtime_error("No artwork preview could be loaded. " + preview_failure);
      return {{{"choices",std::move(rows)}},{}};
    }
    const auto original = [&](game_artwork::kind_e kind, const selection &selected) {
      auto fetched = image(kind,selected,selected.image_url,game_artwork::maximum_asset_bytes);
      if (!fetched.image) throw std::runtime_error(fetched.failure ? fetched.failure->message : "Artwork image is unavailable.");
      return credited_image(*fetched.image,selected,ctx.scope.package_id,ctx.scope.package_digest,ctx.provider_name,ctx.version);
    };
    if (action == "media-set-apply") {
      only_keys(body,{"action","uuid","provider","revision","media_revision","match","items"});
      const auto &items=body.at("items");
      require(items.is_array() && !items.empty() && items.size()<=4,"Choose one to four reviewed images.");
      std::map<std::string,selection> approved;
      for (const auto &item : items) {
        only_keys(item,{"role","selection","review"});
        auto scope=ctx.scope;
        scope.role=label(item.at("role"),16);
        require(std::find(ctx.roles.begin(),ctx.roles.end(),scope.role)!=ctx.roles.end() && !ctx.occupied.contains(scope.role),
                "This role is unavailable or already has an image.");
        auto selected=tokens.get(item.at("review"),stage::reviewed,scope);
        require(match==selected.set_token && selected.match_id==chosen_match.match_id && item.at("selection")==selected.choice_token,
                "The selected artwork or edition changed. Review again.");
        require(approved.emplace(scope.role,std::move(selected)).second,"Each role can be selected once.");
      }
      result prepared{json::object(),{},{}};
      for (const auto &item : items) {
        const auto role=item.at("role").get<std::string>();
        const auto kind=game_artwork::parse_kind(role).value();
        const auto &selected=approved.at(role);
        auto pick=original(kind,selected);
        require(pick.credit.at("image_digest")==selected.image_digest,"The provider image changed. Review the new image before saving.");
        prepared.set.emplace_back(kind,std::move(pick));
      }
      return prepared;
    }
    const bool saving = action == "media-save";
    require(saving || action == "media-preview", "Unknown artwork action");
    if (saving) only_keys(body,{"action","uuid","role","provider","revision","media_revision","match","selection","review","choice"});
    else only_keys(body,{"action","uuid","role","provider","revision","media_revision","match","selection","choice"});
    require(body.at("choice") == "online","Unknown artwork choice");
    const auto &selected_token = body.at("selection");
    auto selected = tokens.get(saving ? body.at("review") : selected_token,saving ? stage::reviewed : stage::choice,ctx.scope);
    require(match == selected.match_token && selected.match_id == chosen_match.match_id &&
            (!saving || selected_token == selected.choice_token), "The selected match or artwork changed. Review again.");
    auto pick = original(ctx.kind,selected);
    const auto hash = pick.credit.at("image_digest").get<std::string>();
    if (saving) {
      require(selected.image_digest == hash, "The provider image changed. Review the new image before saving.");
      return {json::object(),std::move(pick)};
    }
    selected.image_digest=hash; selected.choice_token=selected_token;
    return {{{"asset",pick.credit},{"mime_type",pick.mime},{"image",media_base64(pick.bytes)},
             {"review",tokens.publish(stage::reviewed,ctx.scope,selected)}},{}};
  }
}  // namespace library_catalog::online
