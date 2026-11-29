#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace moonlight_poster {
  // Pango shapes the native SFNT. The console uses the same face in WOFF2.
  inline constexpr char font_asset[] = "fonts/InterVariable.ttf";

  // Presentation for a missing poster on the legacy endpoint. Has no artwork-store access.
  std::string title_png(std::string_view title, const std::filesystem::path &mark,
                        const std::filesystem::path &font);
}
