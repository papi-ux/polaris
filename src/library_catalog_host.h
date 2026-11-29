#pragma once

#include "config.h"
#include "epic_library.h"
#include "library_catalog_sources.h"
#include "process_app_identity.h"

namespace library_catalog {
  inline std::shared_ptr<registry> host(const std::filesystem::path &apps_file = config::stream.file_apps) {
    return for_library(apps_file, apps_file.string() + ".repository-v1.json", POLARIS_ASSETS_DIR);
  }

}  // namespace library_catalog
