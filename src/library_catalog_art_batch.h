// A collection review keeps named choices bound to one saved row and its original grants and revisions.
#pragma once
#include "library_catalog_art_import.h"

namespace library_catalog::art_import::batch {
  inline bool sweep_access_current(const state &s, const json &access) {
    if (!s.error.empty() || !access.is_object() || !access.contains("id") || !access.contains("revision") || access.at("revision") != s.revision) return false;
    if (access.at("id") == "") {
      return std::none_of(s.packages.begin(),s.packages.end(),[](const auto &entry) {
        return entry.second.info.value("provider","") == "steamgriddb";
      });
    }
    const auto it=s.packages.find(field_text(access,"id"));
    return it!=s.packages.end() && it->second.active() && it->second.info.value("provider","")=="steamgriddb" &&
      access.contains("digest") && access.at("digest")==it->second.info.at("digest");
  }
  inline bool missing(const json &value) {
    return value.is_null() || (value.is_string() && value.get_ref<const std::string &>().find_first_not_of(" \t\r\n") == std::string::npos)
      || (value.is_array() && value.empty());
  }

  inline bool missing_field(const json &row, const std::string &field) {
    const auto &key = columns.at(field);
    return !row.contains(key) || missing(row.at(key));
  }

  inline bool missing_role(const json &assets, const std::string &role) {
    auto it = assets.find(role);
    return it == assets.end();
  }

  inline std::string review_key(const scope &ctx, const json &body) {
    const auto id = label(body.at("batch"), 64);
    require(game_artwork::is_valid_uuid(id), "Start a new collection review.");
    return digest(json::array({ctx.fingerprint, id}).dump());
  }

  // Images stay host-side until Apply. One stored group covers all fields and images for one row.
  class choices {
    using clock = std::chrono::steady_clock;
    struct group {
      std::string key;
      clock::time_point expires;
      std::map<std::string, std::pair<std::string, proposal>> slots;
      size_t bytes = 0;
    };
    std::deque<group> groups;
    std::mutex mutex;
    size_t bytes = 0;
    static constexpr size_t limit = 48 * 1024 * 1024;
    static constexpr auto full = "This artwork review is full. Apply or discard the current choices to continue.";
   public:
    json put(const std::string &key, const proposal &p) {
      unsigned char nonce[24];
      require(RAND_bytes(nonce, sizeof nonce) == 1, "Could not prepare a review.");
      const auto token = hex(nonce, sizeof nonce);
      auto out = preview(p, token);
      std::lock_guard lock(mutex);
      const auto now = clock::now();
      std::erase_if(groups, [&](const group &g) {
        if (g.expires > now) return false;
        bytes -= g.bytes;
        return true;
      });
      auto it = std::find_if(groups.begin(), groups.end(), [&](const auto &g) { return g.key == key; });
      const auto &name = p.field.empty() ? p.role : p.field;
      size_t previous = 0;
      if (it != groups.end()) {
        if (const auto old = it->slots.find(name); old != it->slots.end()) previous = old->second.second.bytes.size();
      }
      require((it != groups.end() || groups.size() < 128) && bytes - previous + p.bytes.size() <= limit, full);
      if (it == groups.end()) {
        groups.push_back({key, now + std::chrono::minutes(15), {}});
        it = std::prev(groups.end());
      }
      it->slots.insert_or_assign(name,std::pair{token,p});
      bytes = bytes - previous + p.bytes.size();
      it->bytes = it->bytes - previous + p.bytes.size();
      out["expires_in_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(it->expires-now).count();
      return out;
    }
    void release(const std::string &key) {
      std::lock_guard lock(mutex);
      std::erase_if(groups,[&](const auto &g){
        if (g.key != key) return false;
        bytes -= g.bytes;
        return true;
      });
    }
    std::vector<proposal> selected(const std::string &key, const json &tokens) {
      require(tokens.is_array() && !tokens.empty() && tokens.size() <= columns.size()+3, "Select at least one reviewed field or image.");
      std::lock_guard lock(mutex);
      const auto it = std::find_if(groups.begin(),groups.end(),[&](const auto &g) { return g.key == key && g.expires > clock::now(); });
      require(it != groups.end(), "This game, access or preview changed. Review this game again.");
      std::vector<proposal> result;
      std::set<std::string> seen;
      for (const auto &value : tokens) {
        const auto token = label(value,48);
        auto found = std::find_if(it->slots.begin(), it->slots.end(), [&](const auto &slot){ return slot.second.first == token; });
        require(found != it->slots.end() && seen.insert(found->first).second, "A selected choice changed. Review this game again.");
        result.push_back(found->second.second);
      }
      return result;
    }
  };

  inline json apply(const scope &ctx, json &row, const json &assets, const std::vector<proposal> &selected,
                    const std::function<void(const proposal &)> &save_image) {
    auto next = row;
    json fields=json::array(), roles=json::array(), errors=json::array();
    for (const auto &p : selected) {
      if (!p.field.empty()) {
        require(missing_field(row,p.field), "A field already has a saved value. Review this game again.");
        save_field(next,p); fields.push_back(p.field);
      } else {
        available_role(ctx,p.role);
        require(missing_role(assets,p.role), "This image is already filled. Review this game again.");
      }
    }
    for (const auto &p : selected) if (!p.role.empty()) {
      try { save_image(p); roles.push_back(p.role); }
      catch (const std::exception &e) { errors.push_back({{"choice",p.role},{"message",e.what()}}); }
    }
    row = std::move(next);
    return {{"fields",fields},{"roles",roles},{"errors",errors}};
  }
}
