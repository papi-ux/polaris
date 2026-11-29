// Save a permutation of the console's visible rows into the full, stored library.
#pragma once

#include "library_catalog.h"
#include <initializer_list>

namespace library_catalog {
  // Preview the parser's identity inputs without reloading apps.json or changing
  // the process environment. Only a title or cover containing a substitution
  // needs the environment; commands and other app fields are never expanded.
  template<class Lookup>
  std::string expand_reorder_value(const std::string &raw, Lookup lookup) {
    std::string value;
    for (size_t i = 0; i < raw.size(); ++i) {
      if (raw.compare(i, 2, "$$") == 0) {
        value += '$';
        ++i;
      } else if (raw.compare(i, 2, "$(") == 0) {
        size_t end = i + 2, depth = 1;
        for (; end < raw.size() && depth; ++end) {
          if (raw[end] == '(') ++depth;
          if (raw[end] == ')') --depth;
        }
        require(depth == 0, "The host cannot resolve the game's title or cover.");
        value += lookup(raw.substr(i + 2, end - i - 3));
        i = end - 1;
      } else {
        value += raw[i];
      }
    }
    return value;
  }

  template<class Published, class CalculateIds>
  json reorder_visible_apps(const json &stored, const json &order, const state &catalog,
                            const Published &published, CalculateIds calculate_ids,
                            std::initializer_list<std::string_view> generated_uuids = {}) {
    constexpr auto stale = "The library changed. Reload it before saving its order.";
    require(stored.is_array() && order.is_array() && published.size() >= stored.size(), stale);

    // The game's UUID is case-insensitive on the client API.
    const auto uuid_key = [](std::string uuid) {
      for (auto &c : uuid) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      }
      return uuid;
    };
    std::map<std::string, size_t> by_uuid;
    std::vector<size_t> permutation, visible_slots;
    for (size_t i = 0; i < stored.size(); ++i) {
      const auto uuid = field_text(stored[i], "uuid");
      require(!uuid.empty() && published[i].uuid == uuid && by_uuid.emplace(uuid_key(uuid), i).second, stale);
      permutation.push_back(i);
      if (catalog.visible(stored[i])) visible_slots.push_back(i);
    }
    // Extra host entries are appended by proc::parse. An extra *saved* game,
    // even a hidden one at the end, means the file and the host disagree.
    std::set<std::string_view> generated(generated_uuids);
    std::set<std::string> generated_ids;
    for (size_t i = stored.size(); i < published.size(); ++i) {
      const auto &extra = published[i];
      require(generated.erase(extra.uuid) && !by_uuid.contains(uuid_key(extra.uuid)) &&
              generated_ids.insert(extra.id).second, stale);
    }
    require(order.size() == visible_slots.size(), stale);
    for (size_t i = 0; i < order.size(); ++i) {
      require(order[i].is_string(), stale);
      auto it = by_uuid.find(uuid_key(order[i].get_ref<const std::string &>()));
      require(it != by_uuid.end() && catalog.visible(stored[it->second]), stale);
      permutation[visible_slots[i]] = it->second;
      by_uuid.erase(it);
    }

    // The host assigns IDs before applying source visibility. Compare the
    // prospective ID of every saved row with its currently published ID.
    // Host-generated entries follow these slots and see the same set of IDs.
    std::set<std::string> used;
    auto result = json::array();
    for (size_t slot = 0; slot < permutation.size(); ++slot) {
      const auto original = permutation[slot];
      const auto &game = published[original];
      const auto &row = stored[original];
      const auto [primary, alternate] = calculate_ids(row.value("name", ""), row.value("image-path", ""), static_cast<int>(slot));
      const auto &id = used.contains(primary) ? alternate : primary;
      require(id == game.id && !generated_ids.contains(id) && used.insert(id).second,
              "This order would change a game's launch ID. Choose a different order.");
      result.push_back(row);
    }
    return result;
  }
}  // namespace library_catalog
