/** @file Private Stream compositor environment handoff. */
#pragma once

#include <cerrno>
#include <fcntl.h>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>

#include "compositor_identity_channel.h"

namespace labwc_environment {
  inline constexpr int reader_fd = 6;
  inline constexpr int first_source_fd = reader_fd + 1;
  inline constexpr size_t max_bytes = 65536;
  using settings_t = std::map<std::string, std::string>;

  inline bool child_only(std::string_view key) {
    return key.starts_with("WLR_") || key == "POLARIS_PRIVATE_SESSION" || key == "POLARIS_SESSION_INSTANCE_ID";
  }

  inline bool valid(std::string_view key, std::string_view value) {
    if (key == "POLARIS_PRIVATE_SESSION" || key == "WLR_NO_HARDWARE_CURSORS" || key == "WLR_HEADLESS_OUTPUTS") {
      return value == "1";
    }
    if (key == "WLR_BACKENDS") return value == "headless" || value == "wayland";
    if (key == "WLR_RENDERER") return value == "vulkan";
    if (key == "WLR_RENDER_DRM_DEVICE") {
      constexpr std::string_view prefix = "/dev/dri/renderD";
      return value.starts_with(prefix) && value.size() > prefix.size() &&
             value.find_first_not_of("0123456789", prefix.size()) == value.npos;
    }
    if (key == "POLARIS_SESSION_INSTANCE_ID") {
      return !value.empty() && value.size() <= 128 &&
             value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == value.npos;
    }
    return false;
  }

  // A probe may have no session ID. Only headless compositors use a render node and output count.
  inline bool complete(const settings_t &settings) {
    const auto backend = settings.find("WLR_BACKENDS");
    return settings.contains("POLARIS_PRIVATE_SESSION") && settings.contains("WLR_NO_HARDWARE_CURSORS") &&
           settings.contains("WLR_RENDERER") && backend != settings.end() &&
           (backend->second == "headless" ? settings.contains("WLR_HEADLESS_OUTPUTS") :
                                            !settings.contains("WLR_HEADLESS_OUTPUTS") && !settings.contains("WLR_RENDER_DRM_DEVICE"));
  }

  inline std::optional<std::string> serialize(const settings_t &settings) {
    if (!complete(settings)) return std::nullopt;
    std::string bytes;
    for (const auto &[key, value] : settings) {
      if (!valid(key, value) || value.size() > max_bytes || bytes.size() + key.size() + value.size() + 2 > max_bytes) {
        return std::nullopt;
      }
      bytes.append(key).append("=").append(value).push_back('\0');
    }
    return bytes;
  }

  inline std::optional<settings_t> parse(std::string_view bytes) {
    if (bytes.size() > max_bytes) return std::nullopt;
    settings_t settings;
    while (!bytes.empty()) {
      const auto end = bytes.find('\0');
      if (end == bytes.npos) return std::nullopt;
      const auto record = bytes.substr(0, end);
      const auto separator = record.find('=');
      if (separator == record.npos) return std::nullopt;
      const auto key = record.substr(0, separator);
      const auto value = record.substr(separator + 1);
      if (!valid(key, value) || !settings.emplace(key, value).second) return std::nullopt;
      bytes.remove_prefix(end + 1);
    }
    if (!complete(settings)) return std::nullopt;
    return settings;
  }

  inline std::optional<settings_t> receive(int fd) {
    std::string bytes(max_bytes + 1, '\0');
    size_t used = 0;
    while (used <= max_bytes) {
      const auto count = read(fd, bytes.data() + used, bytes.size() - used);
      if (count < 0 && errno == EINTR) continue;
      if (count < 0) return std::nullopt;
      if (!count) return parse(std::string_view(bytes.data(), used));
      used += count;
    }
    return std::nullopt;
  }

  inline compositor_identity::unique_fd_t prepare_reader(const settings_t &settings) {
    const auto payload = serialize(settings);
    if (!payload) {
      errno = EINVAL;
      return {};
    }
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return {};
    compositor_identity::unique_fd_t reader {ends[0]}, writer {ends[1]};
    // The supervisor has not started yet. Fail if the payload cannot fit without a reader.
    if (fcntl(writer.get(), F_SETFL, O_NONBLOCK) < 0) return {};
    std::string_view remaining {*payload};
    while (!remaining.empty()) {
      const auto count = write(writer.get(), remaining.data(), remaining.size());
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) return {};
      remaining.remove_prefix(count);
    }
    writer = {};
    return compositor_identity::unique_fd_t {fcntl(reader.get(), F_DUPFD_CLOEXEC, first_source_fd)};
  }
}
