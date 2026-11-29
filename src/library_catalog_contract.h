// Portable source API 2.0.0. Inputs and actions are selected from closed capabilities.
#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace library_catalog::contract {
  inline bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
  inline bool digit(char c) { return c >= '0' && c <= '9'; }
  inline bool alnum(char c) { return letter(c) || digit(c); }
  inline bool identifier(std::string_view s) {
    return !s.empty() && s.size() <= 32 && letter(s.front()) &&
      std::all_of(s.begin(),s.end(),[](char c) { return alnum(c) || c == '_'; });
  }
  inline bool record_id(std::string_view s) {
    return !s.empty() && s.size() <= 64 && alnum(s.front()) &&
      std::all_of(s.begin(),s.end(),[](char c) { return alnum(c) || c == '_' || c == '-'; });
  }
  inline bool desktop_id(std::string_view s) {
    if (s.empty() || s.size() > 128 || !letter(s.front()) || !s.ends_with(".desktop")) return false;
    s.remove_suffix(8);
    if (s.find('.') == s.npos) return false;
    while (!s.empty()) {
      const auto dot = s.find('.');
      const auto part = s.substr(0,dot);
      if (part.empty() || !alnum(part.front()) ||
          !std::all_of(part.begin(),part.end(),[](char c) { return alnum(c) || c == '_' || c == '-'; })) return false;
      if (dot == s.npos) return true;
      s.remove_prefix(dot + 1);
    }
    return false;
  }

  // The JSON parser has validated UTF-8. Exclude Unicode Cc/Cf characters
  // from player-visible labels, including bidi overrides and invisible tags.
  inline bool display_text(std::string_view text, size_t limit) {
    if (text.empty() || text.size() > limit) return false;
    constexpr uint32_t ranges[][2] = {
      {0,31},{127,159},{0xad,0xad},{0x600,0x605},{0x61c,0x61c},{0x6dd,0x6dd},
      {0x70f,0x70f},{0x890,0x891},{0x8e2,0x8e2},{0x180e,0x180e},{0x200b,0x200f},
      {0x202a,0x202e},{0x2060,0x2064},{0x2066,0x206f},{0xfeff,0xfeff},{0xfff9,0xfffb},
      {0x110bd,0x110bd},{0x110cd,0x110cd},{0x13430,0x1343f},{0x1bca0,0x1bca3},
      {0x1d173,0x1d17a},{0xe0001,0xe0001},{0xe0020,0xe007f}
    };
    for (size_t i=0; i<text.size();) {
      unsigned char b = text[i++];
      uint32_t cp = b;
      if (b >= 0x80) {
        unsigned n = b < 0xe0 ? 1 : b < 0xf0 ? 2 : 3;
        cp = b & (0x7f >> (n+1));
        while (n-- && i < text.size()) cp = (cp << 6) | (static_cast<unsigned char>(text[i++]) & 63);
      }
      for (const auto &r : ranges) if (cp >= r[0] && cp <= r[1]) return false;
    }
    return true;
  }
}
