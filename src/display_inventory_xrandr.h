/**
 * @file src/display_inventory_xrandr.h
 * @brief Read the connected outputs and their active modes from xrandr --query.
 */
#pragma once

#include <cmath>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace display_inventory {
  struct xrandr_output_t {
    std::string name;
    bool primary {};
    std::optional<int> width, height;
    std::optional<double> refresh_hz;
  };

  inline std::vector<xrandr_output_t> xrandr_outputs(const std::string &query) {
    static const std::regex geometry(R"(^([0-9]+)x([0-9]+)[+-][0-9]+[+-][0-9]+$)");
    std::vector<xrandr_output_t> outputs;
    xrandr_output_t *current = nullptr;
    std::istringstream lines(query);
    for (std::string line; std::getline(lines, line);) {
      if (line.empty()) continue;
      std::istringstream words(line);
      std::string word;
      if (line.front() != ' ' && line.front() != '\t') {
        current = nullptr;
        std::string name, status;
        words >> name >> status;
        if (status != "connected") continue;
        current = &outputs.emplace_back();
        current->name = name;
        while (words >> word) {
          if (word == "primary") current->primary = true;
          std::smatch matches;
          if (word.size() <= 40 && std::regex_match(word, matches, geometry)) {
            std::istringstream w(matches[1].str()), h(matches[2].str());
            int width, height;
            if ((w >> width) && (h >> height) && width > 0 && height > 0) {
              current->width = width;
              current->height = height;
            }
          }
        }
      } else if (current && current->width) {
        // The first column names the mode. Only '*' marks the current rate;
        // '+' alone identifies the preferred mode, which can be different.
        words >> word;
        while (words >> word) {
          const auto star = word.find('*');
          if (star == std::string::npos) continue;
          std::istringstream number(word.substr(0, star));
          double hz;
          if ((number >> hz) && number.eof() && std::isfinite(hz) && hz > 0) {
            current->refresh_hz = hz;
          }
        }
      }
    }
    return outputs;
  }
}  // namespace display_inventory
