#pragma once
#include "library_catalog_wikimedia.h"
#include "library_catalog_artwork_http.h"

namespace library_catalog::wikimedia {
  inline std::string https_get(const std::string &url, size_t limit, long timeout_ms) {
    require(url.starts_with(data_api) || url.starts_with(commons_api) || image_origin(url),
            "Unsupported Wikimedia address.");
    auto response = artwork_http::read(url, limit, timeout_ms);
    if (response.status == 429) throw unavailable("Wikimedia is limiting requests. Try again later.");
    if (response.transfer != CURLE_OK || response.status != 200)
      throw unavailable("Wikimedia is unavailable or its response was too large. Try again later.");
    return std::move(response.bytes);
  }
}
