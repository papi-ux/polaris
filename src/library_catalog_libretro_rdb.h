// Read the flat database rows in Libretro's RARCHDB container. Frame and bound
// each MessagePack value before materializing the one player-selected edition.
#pragma once
#include "library_catalog.h"

namespace library_catalog::libretro::rdb {
  inline constexpr size_t max_bytes = 12 * 1024 * 1024;
  inline constexpr auto invalid = "Libretro’s system database is incomplete or unsupported.";

  class cursor {
    std::string_view data;
    size_t position = 0;

   public:
    explicit cursor(std::string_view bytes) : data(bytes) {}
    bool empty() const { return position == data.size(); }
    size_t offset() const { return position; }
    std::string_view take(size_t size) {
      require(size <= data.size() - position, invalid);
      const auto value = data.substr(position, size);
      position += size;
      return value;
    }
    uint64_t number(size_t bytes) {
      uint64_t result = 0;
      for (unsigned char b : take(bytes)) result = (result << 8) | b;
      return result;
    }
    unsigned byte() { return static_cast<unsigned>(number(1)); }
    uint64_t map_size(unsigned tag) {
      if ((tag & 0xf0) == 0x80) return tag & 15;
      require(tag == 0xde || tag == 0xdf, invalid);
      return number(tag == 0xde ? 2 : 4);
    }
    std::string_view string(unsigned tag) {
      if ((tag & 0xe0) == 0xa0) return take(tag & 31);
      require(tag >= 0xd9 && tag <= 0xdb, invalid);
      return take(number(1u << (tag - 0xd9)));
    }
    uint64_t uint_value(unsigned tag) {
      if (tag < 0x80) return tag;
      require(tag >= 0xcc && tag <= 0xcf, invalid);
      return number(1u << (tag - 0xcc));
    }
    void skip(unsigned tag, unsigned depth = 0) {
      require(depth <= 4, invalid);
      if (tag < 0x80 || tag >= 0xe0 || tag == 0xc0 || tag == 0xc2 || tag == 0xc3) return;
      if ((tag & 0xe0) == 0xa0 || (tag >= 0xd9 && tag <= 0xdb)) { string(tag); return; }
      if (tag >= 0xc4 && tag <= 0xc6) { take(number(1u << (tag - 0xc4))); return; }
      if (tag >= 0xcc && tag <= 0xd3) { take(1u << ((tag - 0xcc) % 4)); return; }
      if (tag == 0xca || tag == 0xcb) { take(tag == 0xca ? 4 : 8); return; }
      size_t items;
      if ((tag & 0xf0) == 0x90) items = tag & 15;
      else if (tag == 0xdc || tag == 0xdd) items = number(tag == 0xdc ? 2 : 4);
      else items = map_size(tag) * 2;
      require(items <= 256, invalid);
      for (size_t i = 0; i < items; ++i) skip(byte(), depth + 1);
    }
  };

  // The source database's description is often just a playlist name. Showing
  // that as a synopsis would replace better player-written copy with a title.
  inline json fields(const json &row) {
    json result = json::object();
    for (const auto key : {"region", "developer", "publisher", "description"}) {
      const auto value = field_text(row, key);
      const std::string_view field(key);
      const size_t limit = field == "description" ? 2800 : field == "region" ? 80 : 240;
      if (contract::display_text(value, limit) && (field != "description" || value != field_text(row, "name")))
        result[key] = value;
    }
    const auto genre = field_text(row, "genre");
    if (contract::display_text(genre, 80)) result["genres"] = json::array({genre});
    const auto users = row.find("users");
    if (users != row.end() && users->is_number_unsigned() && *users > 0 && *users <= 255)
      result["players"] = std::to_string(users->get<unsigned>());
    return result;
  }

  inline std::string box_name(std::string_view edition) {
    // Upstream's thumbnail filename rule retains case, region and revision.
    constexpr std::string_view special = "&*/:\x60<>?\\|\"";
    std::string result(edition);
    for (auto &c : result) if (special.find(c) != special.npos) c = '_';
    return result;
  }
  struct match { json values; bool unique_box = true; };

  inline match exact(std::string_view bytes, const std::string &edition) {
    require(bytes.size() <= max_bytes, invalid);
    cursor header(bytes);
    require(header.take(8) == std::string_view("RARCHDB\0",8), invalid);
    const auto footer_at = header.number(8);
    require(footer_at > 16 && footer_at < bytes.size(), invalid);
    cursor footer(bytes.substr(footer_at));
    require(footer.map_size(footer.byte()) == 1 && footer.string(footer.byte()) == "count", invalid);
    const auto expected = footer.uint_value(footer.byte());
    require(expected <= 100000, invalid);

    const auto rows = bytes.substr(16, footer_at - 16);
    cursor entries(rows);
    const auto basename = box_name(edition);
    match found;
    size_t count = 0;
    for (;;) {
      const auto begin = entries.offset();
      const auto tag = entries.byte();
      if (tag == 0xc0) break;
      const auto size = entries.map_size(tag);
      require(size <= 128 && ++count <= expected, invalid);
      std::string_view name;
      for (size_t i = 0; i < size; ++i) {
        const auto key = entries.string(entries.byte());
        const auto value_tag = entries.byte();
        if (key == "name") {
          require(name.empty(), invalid);
          name = entries.string(value_tag);
        } else entries.skip(value_tag);
      }
      if (name == edition) {
        const auto end = entries.offset();
        require(end - begin <= 64 * 1024, invalid);
        const auto useful = fields(json::from_msgpack(rows.begin() + begin, rows.begin() + end));
        require(found.values.is_null() || found.values == useful,
                "Libretro has conflicting entries for that exact edition. Choose a different release.");
        found.values = useful;
      } else if (name.size() == edition.size() && box_name(name) == basename) {
        found.unique_box = false;
      }
    }
    require(entries.empty() && count == expected, invalid);
    require(!found.values.is_null(), "No exact edition was found for that system. Check the release name, region and revision.");
    return found;
  }
}
