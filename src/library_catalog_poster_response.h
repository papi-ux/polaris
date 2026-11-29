#pragma once

#include "library_catalog_artwork.h"
#include "library_catalog_posters.h"

#include <Simple-Web-Server/server_https.hpp>

#include <functional>

namespace library_catalog {
  // Callers have already authenticated and found this published game. Read
  // its configured poster directly, even before any Library listing has cached it.
  template<class Response, class Request>
  void write_current_poster(const Response &response, const Request &request,
                            const fs::path &appdata, const state &catalog, const proc::ctx_t &app,
                            SimpleWeb::CaseInsensitiveMultimap headers,
                            const std::function<std::string()> &missing_png = {}) {
    std::optional<media_image> image;
    try {
      {
        auto lock = game_artwork::acquire_artwork_override_read_lock();
        const auto configured = local_artwork_candidates(app, appdata);
        const auto view = read_media(appdata, catalog, app.uuid, app.name, proc::uses_bundled_utility_artwork(app),
                                     configured, {}, proc::artwork_launcher_record(app));
        image = current_media_image(catalog, view, "poster");
      }
      // A compatibility URL may supply its own missing image. It never enters the
      // media manifest, a saved file, the fill queue, or the artwork write lock.
      if (!image && missing_png) image = media_image {missing_png(), "image/png", {}};
    } catch (const std::exception &) {
      headers.emplace("Cache-Control", "no-store");
      response->write(SimpleWeb::StatusCode::server_error_service_unavailable, "Saved artwork unavailable", headers);
      return;
    }
    if (!image) {
      headers.emplace("Content-Type", "text/plain");
      headers.emplace("Cache-Control", "no-store");
      response->write(SimpleWeb::StatusCode::client_error_not_found, "No artwork", headers);
      return;
    }
    const auto etag = "\"" + digest(image->bytes) + "\"";
    headers.emplace("ETag", etag);
    headers.emplace("Cache-Control", "private, no-cache");
    if (const auto seen = request->header.find("If-None-Match"); seen != request->header.end() && seen->second == etag) {
      response->write(SimpleWeb::StatusCode::redirection_not_modified, headers);
      return;
    }
    headers.emplace("Content-Type", image->mime);
    response->write(SimpleWeb::StatusCode::success_ok, image->bytes, headers);
  }
}  // namespace library_catalog
