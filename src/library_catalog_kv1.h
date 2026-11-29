// Bounded Valve KeyValues1 reader shared by the app-manifest and folder-registry projections.
#pragma once
#include "library_catalog.h"

namespace library_catalog {
  template<class Field>
  void read_kv1(std::string_view text, Field field) {
    size_t cursor = 0;
    auto space = [&] {
      while (cursor < text.size()) {
        if (std::isspace(static_cast<unsigned char>(text[cursor]))) { ++cursor; continue; }
        if (!text.substr(cursor).starts_with("//")) break;
        cursor = text.find('\n', cursor);
        if (cursor == text.npos) cursor = text.size();
      }
    };
    auto word = [&]() {
      space();
      require(cursor < text.size() && text[cursor++] == '"', "Expected quoted record field");
      std::string token;
      while (cursor < text.size() && text[cursor] != '"') {
        char c = text[cursor++];
        if (c == '\\') { require(cursor < text.size(), "Incomplete record escape"); c = text[cursor++]; }
        require(c != '\0' && token.size() < 4096, "Invalid record field");
        token += c;
      }
      require(cursor < text.size(), "Truncated record field");
      ++cursor;
      return token;
    };
    std::vector<std::string> parents {word()};
    space();
    require(cursor < text.size() && text[cursor++] == '{', "Invalid record document");
    while (!parents.empty()) {
      space();
      require(cursor < text.size(), "Truncated record object");
      if (text[cursor] == '}') { ++cursor; parents.pop_back(); continue; }
      auto key = word();
      space();
      if (cursor < text.size() && text[cursor] == '{') {
        ++cursor;
        require(parents.size() < 24, "Record nesting exceeds limit");
        field(parents,key,nullptr);
        parents.push_back(std::move(key));
      } else {
        const auto value = word();
        field(parents,key,&value);
      }
    }
    space();
    require(cursor == text.size(), "Unexpected record data");
  }

  inline json kv1_fields(std::string_view text) {
    json fields = json::object();
    read_kv1(text,[&](const auto &parents, const auto &key, const std::string *value) {
      if (parents.size() == 1 && value) {
        require(!fields.contains(key) && fields.size() < 256, "Duplicate or oversized record");
        fields[key] = *value;
      }
    });
    return fields;
  }
}  // namespace library_catalog
