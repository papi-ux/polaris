#pragma once

#include "library_catalog.h"

#include <chrono>

namespace library_catalog::autofill {
  // Extra misses beyond the exact set are covered by one ordered cursor per adapter.
  // A new UUID after that cursor is still visited on the current sweep.
  class retry_windows {
    using seconds = std::chrono::seconds;
    struct overflow { std::string through; int64_t expires = 0; };
    fs::path path;
    size_t capacity;
    std::map<std::string,int64_t> until, backoff;
    std::map<std::string,overflow> pages;
    static constexpr int64_t six_hours = 6 * 60 * 60;
    static constexpr int64_t max_retry = 30 * 24 * 60 * 60;
    bool dirty = false;
    unsigned changes = 0;

    static int64_t now() {
      return std::chrono::duration_cast<seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    static bool live(const json &value, int64_t time, int64_t bound) {
      return value.is_number_integer() && value > time && value <= time + bound;
    }
    void changed() {
      dirty = true;
      if (++changes == 1 || changes % 32 == 0) flush();
    }
   public:
    explicit retry_windows(size_t limit = 4096): capacity(limit) {}
    ~retry_windows() { flush(); }

    void flush() {
      if (!dirty || path.empty()) return;
      try {
        json cursors = json::object();
        for (const auto &[adapter,page] : pages) cursors[adapter] = {page.through,page.expires};
        atomic_write(path,json{{"entries",until},{"cursors",cursors},{"backoff",backoff}}.dump());
        dirty = false;
      } catch (const std::exception &) { /* Saved artwork and library data do not depend on retry receipts. */ }
    }
    void open(const fs::path &profile) {
      const auto next = fs::path(profile.string() + ".artwork-retry-v1.json");
      if (next == path) return;
      flush(); path = next; until.clear(); pages.clear(); backoff.clear(); changes = 0; dirty = false;
      try {
        if (!fs::exists(path)) return;
        const auto saved = parse(read_catalog_file(path,512 * 1024));
        const auto &entries = saved.at("entries"), &cursors = saved.at("cursors"), &delays = saved.at("backoff");
        if (!entries.is_object() || entries.size() > capacity || !cursors.is_object() || !delays.is_object()) return;
        const auto time = now();
        for (const auto &[key,expiration] : entries.items())
          if (valid_digest(key) && live(expiration,time,six_hours)) until.emplace(key,expiration.get<int64_t>());
        for (const auto &id : {"steamgriddb","libretro-artwork"}) {
          if (delays.contains(id) && live(delays.at(id),time,max_retry+1)) backoff[id] = delays.at(id).get<int64_t>();
          if (!cursors.contains(id)) continue;
          const auto &c = cursors.at(id);
          if (c.is_array() && c.size() == 2 && c[0].is_string() && game_artwork::is_valid_uuid(c[0].get<std::string>()) && live(c[1],time,six_hours))
            pages[id] = {c[0].get<std::string>(),c[1].get<int64_t>()};
        }
      } catch (const std::exception &) { until.clear(); pages.clear(); backoff.clear(); }
    }
    void expire() {
      const auto time = now();
      std::erase_if(until,[&](const auto &e){ return e.second <= time; });
      std::erase_if(pages,[&](const auto &e){ return e.second.expires <= time; });
      std::erase_if(backoff,[&](const auto &e){ return e.second <= time; });
    }
    bool blocked(const std::string &provider) const { return backoff.contains(provider); }
    bool skip(const std::string &key,const std::string &provider,const std::string &uuid) const {
      const auto it = pages.find(provider);
      return until.contains(key) || (it != pages.end() && uuid <= it->second.through);
    }
    void miss(const std::string &key,const std::string &provider,const std::string &uuid) {
      if (until.size() < capacity) until[key] = now() + six_hours;
      else {
        auto &page = pages[provider];
        if (page.through.empty()) page.expires = now() + six_hours;
        page.through = std::max(uuid,page.through);
      }
      changed();
    }
    void unavailable(const std::string &provider,seconds delay) {
      // Persist whole seconds without shortening a provider's minimum delay on restart.
      const auto current = std::chrono::ceil<seconds>(std::chrono::system_clock::now().time_since_epoch());
      backoff[provider] = current.count() + std::clamp<int64_t>(delay.count(),60,max_retry);
      dirty = true;
      flush();
    }
    seconds wait() const {
      auto end = now() + six_hours;
      for (const auto &[_,expiry] : until) end = std::min(end,expiry);
      for (const auto &[_,expiry] : backoff) end = std::min(end,expiry);
      for (const auto &[_,page] : pages) end = std::min(end,page.expires);
      return seconds(std::max<int64_t>(1,end - now()));
    }
  };
}
