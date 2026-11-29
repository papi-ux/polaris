#pragma once

#include "game_artwork_provider.h"
#include "library_catalog.h"

#include <atomic>

namespace library_catalog::autofill {
  json status(const state &catalog, bool key_configured);
  using transport_factory = std::function<game_artwork::providers::transport_t()>;
  void run(const std::atomic_bool &stopping, std::mutex &library_mutex,
           const std::function<bool()> &key_configured, const transport_factory &transport);
}
