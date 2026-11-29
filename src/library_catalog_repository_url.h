// An owner enters one static index. Object addresses are derived from its directory and a validated SHA-256.
#pragma once

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>

namespace library_catalog {
  struct repository_address {
    std::string url;
    std::string origin;

    static repository_address parse(std::string_view input) {
      constexpr std::string_view scheme = "https://";
      const auto check = [](bool ok) {
        if (!ok) throw std::invalid_argument("Enter a full HTTPS index.json URL without credentials, a query or a fragment.");
      };
      check(input.size() <= 2048 && input.starts_with(scheme) && input.ends_with("/index.json"));
      input.remove_prefix(scheme.size());
      const auto slash = input.find('/');
      check(slash != input.npos && slash > 0);
      const auto authority = input.substr(0, slash);
      const auto bracket_end = authority.find(']');
      const bool ipv6 = authority.front() == '[';
      if (ipv6) check(bracket_end != authority.npos && bracket_end > 1);
      const auto colon = ipv6 ? bracket_end + 1 : authority.find(':');
      const auto host = authority.substr(0, colon);
      const auto hex_digit = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
      };
      const auto alnum = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
      };
      if (ipv6) {
        const auto literal = host.substr(1, host.size() - 2);
        check(literal.find(':') != literal.npos && literal.size() <= 45 &&
          std::all_of(literal.begin(), literal.end(), [&](char c) { return hex_digit(c) >= 0 || c == ':' || c == '.'; }));
      } else {
        check(!host.empty() && host.size() <= 253 && host.front() != '.' && host.back() != '.');
        for (size_t pos = 0; pos < host.size();) {
          const auto dot = host.find('.', pos);
          const auto label = host.substr(pos, dot - pos);
          check(!label.empty() && label.size() <= 63 && alnum(label.front()) && alnum(label.back()) &&
                std::all_of(label.begin(), label.end(), [&](char c) { return alnum(c) || c == '-'; }));
          if (dot == host.npos) break;
          pos = dot + 1;
        }
      }
      std::string origin(scheme);
      for (const char c : host) origin += c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
      if (colon < authority.size()) {
        check(authority[colon] == ':');
        const auto port = authority.substr(colon + 1);
        unsigned value = 0;
        const auto last = port.data() + port.size();
        const auto parsed = std::from_chars(port.data(), last, value);
        check(parsed.ec == std::errc{} && parsed.ptr == last && value > 0 && value <= 65535);
        if (value != 443) origin += ':' + std::to_string(value);
      }
      const auto path = input.substr(slash);
      const auto plain = [&](char c) { return alnum(c) || std::string_view("-._~").find(c) != std::string_view::npos; };
      std::string canonical;
      for (size_t start = 1; start < path.size();) {
        const auto next = path.find('/', start);
        const auto segment = path.substr(start, next - start);
        check(!segment.empty());
        std::string normalized;
        for (size_t i = 0; i < segment.size(); ++i) {
          const char c = segment[i];
          if (c != '%') {
            check(plain(c) || std::string_view("!$&'()+,;=:@").find(c) != std::string_view::npos);
            normalized += c;
            continue;
          }
          check(i + 2 < segment.size());
          const int high = hex_digit(segment[i + 1]), low = hex_digit(segment[i + 2]);
          check(high >= 0 && low >= 0);
          const char decoded = static_cast<char>(high * 16 + low);
          check(static_cast<unsigned char>(decoded) >= 32 && decoded != 127 &&
                std::string_view("/\\%?#").find(decoded) == std::string_view::npos);
          if (plain(decoded)) normalized += decoded;
          else {
            constexpr char digits[] = "0123456789ABCDEF";
            normalized += '%';
            normalized += digits[high];
            normalized += digits[low];
          }
          i += 2;
        }
        check(normalized != "." && normalized != "..");
        canonical += '/' + normalized;
        if (next == path.npos) break;
        start = next + 1;
      }
      return {origin + canonical, origin};
    }

    std::string object(const std::string &sha) const {
      return url.substr(0, url.rfind('/') + 1) + "packages/" + sha + ".json";
    }
  };
}  // namespace library_catalog
