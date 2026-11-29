#pragma once
#include "library_catalog_artwork_http.h"
#include "library_catalog_libretro.h"

namespace library_catalog::libretro {
  struct temporary_failure : std::runtime_error {
    curl_off_t retry_after;
    temporary_failure(const char *message,curl_off_t delay): std::runtime_error(message),retry_after(delay) {}
  };
  inline std::string https_get(const std::string &url, size_t limit, long timeout_ms) {
    require(upstream_url(url), "Unsupported Libretro address.");
    auto response = artwork_http::read(url, limit, timeout_ms);
    if (response.status == 404 && url.ends_with(".png"))
      throw std::invalid_argument("Libretro has no box art for this exact edition. You can still use its game details.");
    if (response.status == 404) throw std::invalid_argument("Libretro has no database for this system.");
    if (response.status == 429) throw temporary_failure("Libretro is limiting requests. Try again later.",response.retry_after);
    if (response.transfer == CURLE_WRITE_ERROR) throw std::runtime_error("The Libretro response exceeded the import size limit.");
    if (response.transfer != CURLE_OK || response.status != 200)
      throw temporary_failure("Libretro could not be reached. Check the connection and try again.",response.retry_after);
    return std::move(response.bytes);
  }
}
