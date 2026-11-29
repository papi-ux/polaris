// Read one directory chosen in the Linux host's ROM folder picker.
#pragma once
#include "library_catalog_linux_inputs.h"

#ifdef __linux__
#include <pwd.h>

namespace library_catalog::rom_browser {
  inline bool visible_name(const std::string &name) {
    return !name.empty() && name.front() != '.' && name.find('/') == name.npos && linux_source_text(name, 255);
  }

  inline std::string mount_path(const std::string &encoded) {
    std::string result;
    for (size_t i = 0; i < encoded.size(); ++i) {
      if (encoded[i] == '\\' && i + 3 < encoded.size()) {
        const auto digits = encoded.substr(i + 1, 3);
        if (digits == "040" || digits == "011" || digits == "012" || digits == "134") {
          result += static_cast<char>(std::stoi(digits, nullptr, 8));
          i += 3;
          continue;
        }
      }
      result += encoded[i];
    }
    return result;
  }

  inline bool accessible_directory(int fd, struct statx &info) {
    constexpr auto flags = STATX_MNT_ID | STATX_INO | STATX_TYPE;
    return fd >= 0 && ::faccessat(fd, ".", R_OK | X_OK, AT_EACCESS) == 0 &&
           ::statx(fd, "", AT_EMPTY_PATH | AT_NO_AUTOMOUNT, flags, &info) == 0 &&
           (info.stx_mask & flags) == flags && S_ISDIR(info.stx_mode);
  }

  struct location {
    fs::path path;
    std::string label, id;
    uint64_t mount, inode;
  };

  inline std::vector<location> locations(const fs::path &home) {
    std::vector<location> found;
    const auto add = [&](const fs::path &path, const std::string &label, uint64_t mount = 0) {
      try {
        catalog_fd fd {open_catalog_path(path, true)};
        struct statx info {};
        if (!accessible_directory(fd.fd, info) || (mount && mount != info.stx_mnt_id)) return;
        const auto id = digest(json::array({path.string(), info.stx_mnt_id, info.stx_ino}).dump());
        found.push_back({path, label, id, info.stx_mnt_id, info.stx_ino});
      } catch (const std::system_error &) {}  // Disconnected drive or inaccessible ancestor.
    };
    // Some service configurations set HOME to a system directory. It is not a player location.
    static const std::set<fs::path> system_roots {"/","/bin","/boot","/dev","/etc","/home","/lib","/lib64","/media",
      "/mnt","/opt","/proc","/root","/run","/sbin","/srv","/sys","/tmp","/usr","/var"};
    struct stat home_stat {};
    if (home.is_absolute() && home == home.lexically_normal() && !system_roots.contains(home) &&
        ::lstat(home.c_str(), &home_stat) == 0 && home_stat.st_uid == ::geteuid() && S_ISDIR(home_stat.st_mode))
      add(home, "Home");
    struct passwd user {}, *owner = nullptr;
    std::array<char, 16384> buffer {};
    const bool named = !::getpwuid_r(::geteuid(), &user, buffer.data(), buffer.size(), &owner) && owner;
    const fs::path account = named ? owner->pw_name : "";
    std::ifstream mounts("/proc/self/mountinfo");
    std::string line;
    std::set<dev_t> system_devices;
    for (const auto &dir : system_roots) {
      // /mnt and /media are locations for game volumes; their own devices can be game storage.
      if (dir == "/mnt" || dir == "/media") continue;
      struct stat st {};
      if (!::stat(dir.c_str(), &st)) system_devices.insert(st.st_dev);
    }
    for (size_t count = 0; count < 8192 && found.size() < 65 && std::getline(mounts, line); ++count) {
      if (line.size() > 32768) continue;
      std::istringstream fields(line);
      uint64_t id;
      std::string parent, dev, subpath, path_text;
      if (!(fields >> id >> parent >> dev >> subpath >> path_text)) continue;
      // A system pseudo-filesystem mounted under a drive directory is still a system location.
      static const std::set<std::string> volumes {"ext2","ext3","ext4","xfs","btrfs","bcachefs","zfs","f2fs",
        "vfat","exfat","ntfs","ntfs3","fuseblk","fuse.exfat","udf","iso9660","cifs","smb3","nfs","nfs4","fuse.sshfs","tmpfs"};
      const auto separator = line.find(" - ");
      if (separator == line.npos) continue;
      const auto start = separator + 3;
      if (!volumes.contains(line.substr(start, line.find(' ', start) - start))) continue;
      const fs::path path = mount_path(path_text);
      if (!visible_name(path.filename().string()) || path == home) continue;
      const auto dir = path.parent_path();
      if (dir != "/mnt" && dir != "/media" &&
          !(named && (dir == fs::path("/run/media") / account || dir == fs::path("/media") / account))) continue;
      const fs::path backing = mount_path(subpath);
      // A bind alias of the OS filesystem must not turn system or private folders into drive roots.
      struct stat device {};
      if (::lstat(path.c_str(), &device) || !S_ISDIR(device.st_mode)) continue;
      if (system_devices.contains(device.st_dev)) {
        const auto relative = backing.lexically_relative(home);
        if (relative.empty() || !std::all_of(relative.begin(), relative.end(),
            [](const fs::path &part) { return visible_name(part.string()); })) continue;
        // Mountinfo reports paths relative to a filesystem. Verify the named home directory
        // actually denotes this inode before admitting a bind alias on a shared OS device.
        try {
          catalog_fd original {open_catalog_path(backing, true)};
          struct stat checked {};
          if (::fstat(original.fd, &checked) || checked.st_dev != device.st_dev || checked.st_ino != device.st_ino) continue;
        } catch (const std::system_error &) { continue; }
      }
      const auto backing_parts = backing.relative_path();
      if (std::any_of(backing_parts.begin(), backing_parts.end(), [](const auto &part) { return !visible_name(part.string()); })) continue;
      add(path, path.string(), id);
    }
    return found;
  }

  inline json browse(const fs::path &home, const json &body) {
    const auto roots = locations(home);
    json result = {{"roots", json::array()}, {"directories", json::array()}, {"segments", json::array()}};
    for (const auto &root : roots) result["roots"].push_back({{"id", root.id}, {"label", root.label}});
    if (!body.contains("root")) {
      require(!body.contains("segments"), "Choose a host location first.");
      return result;
    }
    const auto &segments = body.at("segments");
    require(segments.is_array() && segments.size() <= 48, "Choose a folder inside a listed location.");
    const auto root = std::find_if(roots.begin(), roots.end(), [&](const auto &r) { return body.at("root") == r.id; });
    require(root != roots.end(), "This location is unavailable. Choose a current host location.");
    const char *unavailable = "This folder is unavailable. Check the host drive and its read permissions.";
    auto path = root->path;
    catalog_fd dir {open_catalog_path(path, true)};
    struct statx info {};
    require(accessible_directory(dir.fd, info) && info.stx_mnt_id == root->mount && info.stx_ino == root->inode, unavailable);
    for (const auto &value : segments) {
      const auto part = label(value, 255);
      require(visible_name(part), "Choose a visible folder inside this location.");
      catalog_fd next {::openat(dir.fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
      require(accessible_directory(next.fd, info) && info.stx_mnt_id == root->mount, unavailable);
      std::swap(dir.fd, next.fd);
      path /= part;
    }
    require(path.native().size() <= 4096, "The selected path is too long.");
    result["root"] = root->id;
    result["segments"] = segments;
    result["path"] = path.string();
    // Select a large shelf even when its contents exceed the browse budget. Retain
    // only directory names. Files with a known type need no stat or open at all.
    catalog_fd stream_fd {::openat(dir.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    struct close_stream { void operator()(DIR *stream) const { ::closedir(stream); } };
    std::unique_ptr<DIR, close_stream> stream {stream_fd.fd >= 0 ? ::fdopendir(stream_fd.fd) : nullptr};
    require(bool(stream), unavailable);
    stream_fd.fd = -1;  // The directory stream now owns this descriptor.
    std::vector<std::string> directories;
    result["partial"] = false;
    for (size_t examined = 0;;) {
      errno = 0;
      const auto *entry = ::readdir(stream.get());
      if (!entry) { require(errno == 0, unavailable); break; }
      if (++examined > 8192 || directories.size() == 256) { result["partial"] = true; break; }
      if (entry->d_type != DT_UNKNOWN && entry->d_type != DT_DIR) continue;
      std::string name(entry->d_name);
      if (!visible_name(name)) continue;
      catalog_fd child {::openat(dir.fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
      if (accessible_directory(child.fd, info) && info.stx_mnt_id == root->mount)
        directories.push_back(std::move(name));
    }
    std::sort(directories.begin(), directories.end());
    result["directories"] = std::move(directories);
    return result;
  }
}
#endif
