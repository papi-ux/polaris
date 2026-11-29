#pragma once

#include <string>
#include <tuple>

namespace proc {
  // Installed assets take precedence over the assets directory beside the host executable.
  std::string resolve_bundled_asset(const std::string &asset_name);
  /**
   * @brief Calculate a stable id based on name and image data
   * @return Tuple of id calculated without index (for use if no collision) and one with.
   */
  std::tuple<std::string, std::string> calculate_app_id(const std::string &app_name, std::string app_image_path, int index);

  std::string validate_app_image_path(std::string app_image_path);
}  // namespace proc
