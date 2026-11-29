/**
 * @file src/platform/linux/gamescope_build.h
 * @brief The gamescope executable and producer capability selected for one session.
 */
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace platf::gamescope_build {
  struct selection_t {
    std::filesystem::path executable;
    std::string source;
    std::string stamp;
    std::string diagnostic;
    std::filesystem::path manifest;
    /// #779: a Nix-wrapped build's .gamescope-wrapped payload, as file_identity() read it around the probe that
    /// gave this stamp; empty for a direct executable, or when the payload changed while it was probed.
    std::string probed_payload_identity;

    bool hdr_enabled(bool requested) const {
      return requested && stamp.starts_with("+polhdr");
    }

    bool can_attach(const std::filesystem::path &running, bool requested, bool hdr_flag) const;
  };

  inline bool same_build(const std::filesystem::path &selected, const std::filesystem::path &running) {
    if (selected.empty() || selected.parent_path() != running.parent_path()) {
      return false;
    }
    const auto name = selected.filename();
    const auto peer = running.filename();
    return name == peer ||
           (name == "gamescope" && peer == ".gamescope-wrapped") ||
           (name == ".gamescope-wrapped" && peer == "gamescope");
  }

  selection_t resolve(const std::filesystem::path &runtime_library,
                      const std::string &override, const std::filesystem::path &packaged,
                      const std::filesystem::path &on_path);
  selection_t resolve_default();

  /**
   * @brief The selection resolve() last made for these inputs, without probing.
   * @return Nothing when resolve() has not run for exactly these files (path,
   *         identity and modification time), or while a version probe is in
   *         progress. Never starts a process.
   */
  std::optional<selection_t> cached(const std::filesystem::path &runtime_library, const std::string &override,
                                    const std::filesystem::path &packaged, const std::filesystem::path &on_path);

  /** @brief cached() for resolve_default()'s inputs. */
  std::optional<selection_t> cached_default();

  std::string file_identity(const std::filesystem::path &path);
}  // namespace platf::gamescope_build
