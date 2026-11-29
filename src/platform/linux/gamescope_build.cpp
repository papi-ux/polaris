/**
 * @file src/platform/linux/gamescope_build.cpp
 * @brief Share the idle/nested launchers' build selection and cache its version probe.
 */
#include "gamescope_build.h"

#include "executable_path.h"
#include "gamescope_session_helper.h"
#include "misc.h"
#include "src/logging.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <optional>
#include <sstream>
#include <sys/stat.h>

namespace platf::gamescope_build {
  namespace fs = std::filesystem;
  namespace {
    struct file_identity_t {
      fs::path path;
      dev_t device {};
      ino_t inode {};
      time_t modified {};
      long nsec {};
      mode_t mode {};
      bool access_denied {};

      bool operator==(const file_identity_t &) const = default;
    };

    file_identity_t identity(const fs::path &path) {
      file_identity_t id {path};
      struct stat st {};
      if (path.empty()) return id;
      if (::stat(path.c_str(), &st) == 0) {
        std::error_code ec;
        const auto canonical = fs::canonical(path, ec);
        if (!ec) {
          id = {canonical, st.st_dev, st.st_ino, st.st_mtim.tv_sec, st.st_mtim.tv_nsec, st.st_mode};
        }
      } else {
        id.access_denied = errno == EACCES;
      }
      return id;
    }

    // One cache for resolve() and cached(): the last selection and the exact
    // inputs it was made from. resolve() holds the mutex across its probe.
    using key_t = std::pair<std::string, std::array<file_identity_t, 4>>;
    std::mutex cache_mutex;
    std::optional<key_t> last_key;
    selection_t last;
    /// #779: a Nix-wrapped build's .gamescope-wrapped payload when `last` was probed. The wrapper the inputs
    /// name can stay the same while the payload, which is what runs and what the stamp describes, changes:
    /// then the stamp is probed again (review of 578baa56, finding 7).
    file_identity_t last_payload;

    file_identity_t payload_identity(const selection_t &build) {
      if (build.executable.filename() != "gamescope") return {};
      return identity(build.executable.parent_path() / ".gamescope-wrapped");
    }

    /// A Nix-wrapped build's payload beside a wrapper named gamescope; empty for any other executable.
    fs::path payload_beside(const fs::path &executable) {
      if (executable.filename() != "gamescope") return {};
      return executable.parent_path() / ".gamescope-wrapped";
    }

    key_t cache_key(const fs::path &runtime_library, const std::string &override,
                    const fs::path &packaged, const fs::path &on_path) {
      const auto override_path = linux_util::find_executable_in_path(override);
      return {override, {identity(runtime_library), identity(override_path), identity(packaged), identity(on_path)}};
    }

    struct default_inputs_t {
      fs::path runtime_library;
      std::string override;
      fs::path packaged;
      fs::path on_path;
    };

    default_inputs_t default_inputs() {
      const char *override = std::getenv("POLARIS_GAMESCOPE_BIN");
      return {gamescope_session_helper::bundled_runtime_library(), override ? override : "",
              "/usr/libexec/polaris/gamescope/bin/gamescope", linux_util::find_executable_in_path("gamescope")};
    }
  }  // namespace

  bool selection_t::can_attach(const fs::path &running, bool requested, bool hdr_flag) const {
    return same_build(executable, running) && (!requested || hdr_enabled(true)) && hdr_flag == requested;
  }

  selection_t resolve(const fs::path &runtime_library, const std::string &override,
                      const fs::path &packaged, const fs::path &on_path) {
    const auto key = cache_key(runtime_library, override, packaged, on_path);
    const auto &files = key.second;
    std::lock_guard guard(cache_mutex);
    if (last_key && *last_key == key && payload_identity(last) == last_payload) {
      return last;
    }

    selection_t build;
    // #779: each candidate's wrapped payload as it was before the probe, so a payload replaced while the probe
    // ran is never paired with the stamp it printed (review of 633b0d92, the finding 7 follow-up).
    const auto override_path = linux_util::find_executable_in_path(override);
    const std::array<std::pair<fs::path, std::string>, 3> payloads_before {{
      {override_path, file_identity(payload_beside(override_path))},
      {packaged, file_identity(payload_beside(packaged))},
      {on_path, file_identity(payload_beside(on_path))},
    }};
    bool payload_changed = false;
    if (!override.empty() || files[2].inode || files[2].access_denied || files[3].inode) {
      // All three entry points run the very same resolver. Its bounded version
      // probe handles gamescope banners on stderr and nonzero version exits.
      const auto bash = linux_util::is_executable_file("/bin/bash") ? "/bin/bash" : "bash";
      const auto result = run_process_argv_capture(
        {bash, runtime_library.string(), "--resolve-build", override, packaged.string(), on_path.string()},
        std::chrono::seconds(11), 32 * 1024);
      std::istringstream fields(result.output);
      std::string exe, manifest;
      if (result.exit_status == 0 && !result.timed_out && !result.truncated &&
          std::getline(fields, exe, '\0') && std::getline(fields, build.source, '\0') &&
          std::getline(fields, build.stamp, '\0') && std::getline(fields, build.diagnostic, '\0') &&
          std::getline(fields, manifest, '\0') && fields.peek() == EOF) {
        build.executable = exe;
        build.manifest = manifest;
        build.probed_payload_identity = file_identity(payload_beside(build.executable));
        for (const auto &[candidate, before] : payloads_before) {
          if (!candidate.empty() && candidate == build.executable && before != build.probed_payload_identity) {
            payload_changed = true;
            build.probed_payload_identity.clear();
          }
        }
      } else {
        build = {};
        build.diagnostic = "Could not resolve gamescope using " + runtime_library.string();
        if (!override.empty()) {
          build.diagnostic += " (POLARIS_GAMESCOPE_BIN=" + override + ")";
        }
      }
    }

    if (!build.diagnostic.empty()) {
      BOOST_LOG(error) << build.diagnostic;
    }
    if (payload_changed) {
      // Not kept: the next resolve probes the payload that is there then.
      BOOST_LOG(warning) << "gamescope_build: the wrapped payload of " << build.executable.string()
                         << " changed while it was probed; it is probed again before a launch uses it";
      last_key.reset();
      return build;
    }
    last_key.emplace(key);
    last = build;
    last_payload = payload_identity(build);
    return build;
  }

  std::optional<selection_t> cached(const fs::path &runtime_library, const std::string &override,
                                    const fs::path &packaged, const fs::path &on_path) {
    const auto key = cache_key(runtime_library, override, packaged, on_path);
    // A reader never waits for a version probe in progress.
    std::unique_lock guard(cache_mutex, std::try_to_lock);
    if (!guard || !last_key || *last_key != key || payload_identity(last) != last_payload) {
      return std::nullopt;
    }
    return last;
  }

  selection_t resolve_default() {
    const auto inputs = default_inputs();
    return resolve(inputs.runtime_library, inputs.override, inputs.packaged, inputs.on_path);
  }

  std::string file_identity(const std::filesystem::path &path) {
    struct stat st {};
    if (path.empty() || ::stat(path.c_str(), &st) != 0) return {};
    char nanoseconds[16];
    std::snprintf(nanoseconds, sizeof(nanoseconds), "%09ld", static_cast<long>(st.st_mtim.tv_nsec));
    return std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" +
           std::to_string(static_cast<unsigned long long>(st.st_ino)) + ":" +
           std::to_string(static_cast<long long>(st.st_size)) + ":" +
           std::to_string(static_cast<long long>(st.st_mtim.tv_sec)) + "." + nanoseconds;
  }

  std::optional<selection_t> cached_default() {
    const auto inputs = default_inputs();
    return cached(inputs.runtime_library, inputs.override, inputs.packaged, inputs.on_path);
  }
}  // namespace platf::gamescope_build
