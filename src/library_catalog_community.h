// Network preparation is independent of the Library and catalog locks. The host calls the returned
// operation only after checking the owner's current session and CSRF protection again.
#pragma once

#include "library_catalog.h"

namespace library_catalog::community {
  using fetch_bytes = std::function<std::string(const std::string &, size_t)>;
  using commit = std::function<json()>;

  inline bool remote_action(const json &body) {
    const auto action = field_text(body,"action");
    return action == "repository-preview" || action == "repository-add" || action == "repository-refresh" ||
           (body.contains("source_id") && (action == "inspect" || action == "install" || action == "update"));
  }

  inline commit prepare(registry &catalog, const json &body, const fetch_bytes &fetch) {
    const auto action = body.at("action").get<std::string>();
    const auto start = catalog.snapshot();
    require(start->error.empty(), "Catalog storage is unavailable.");
    if (action != "inspect" && action != "repository-preview")
      require(body.at("revision") == start->revision, "Catalog changed. Review the current version.");

    if (action == "repository-preview" || action == "repository-add" || action == "repository-refresh") {
      if (action == "repository-preview") only_keys(body,{"action","url"});
      else if (action == "repository-add") only_keys(body,{"action","url","index_sha256","revision"});
      else only_keys(body,{"action","source_id","revision"});
      const auto address = action == "repository-refresh" ? start->repository(body)->address :
                           repository_address::parse(body.at("url").get<std::string>());
      if (action == "repository-add") {
        require(valid_digest(body.at("index_sha256").get<std::string>()), "Preview this repository before adding it.");
        require(!start->repositories.contains(digest(address.url)), "This repository is already connected.");
        require(start->repositories.size() < max_community_repositories, "Remove a repository before adding another.");
      }
      auto repo = std::make_shared<community_repository>(address, fetch(address.url,max_repository_index));
      if (action == "repository-preview") {
        auto preview = repo->summary();
        preview["offers"] = json::array();
        repo->append_offers(preview["offers"]);
        return [revision=start->revision,preview=std::move(preview)] { return json{{"repository",preview},{"revision",revision}}; };
      }
      return [&catalog,body,repo=std::move(repo)] {
        catalog.edit_repository(body,repo);
        return catalog.listing(*catalog.snapshot(),true);
      };
    }

    const bool inspecting = action == "inspect";
    if (inspecting) only_keys(body,{"action","source_id","repository","index_sha256","package_sha256"});
    else {
      require(action == "install" || action == "update", "Unsupported repository action.");
      only_keys(body,{"action","id","confirmed","revision","grant","source_id","repository","index_sha256","package_sha256"});
    }
    const auto source = start->repository(body);
    const auto &row = source->selection(body);
    const auto sha = row.at("sha256").get<std::string>();
    if (!inspecting)
      require(row.at("id") == body.at("id") && body.at("confirmed") == sha && !body.value("grant",false),
              "Review these exact bytes first. Access is granted separately.");
    // Refresh is a separate player decision. Detect a changed remote index even if it still serves the old object.
    require(digest(fetch(source->address.url,max_repository_index)) == source->index.sha,
            "The repository index changed. Refresh the repository and review the package again.");
    auto pkg = indexed_package(row,fetch(source->address.object(sha),row.at("bytes").get<size_t>()),"community",source->index.sha);
    bind_community_package(pkg,source->address,source->id);
    return [&catalog,body,inspecting,pkg=std::move(pkg)]() mutable {
      if (inspecting) {
        catalog.snapshot()->repository(body)->selection(body);
        return json{{"candidate",pkg.info}};
      }
      catalog.change(body,{},std::move(pkg));
      return catalog.listing(*catalog.snapshot(),true);
    };
  }
}  // namespace library_catalog::community
