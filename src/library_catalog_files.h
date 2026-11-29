// Bounded reads beneath a host-selected directory. Package data never supplies a filesystem path.
#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <iterator>
#include <system_error>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace library_catalog {
#ifndef _WIN32
  struct catalog_fd {
    int fd = -1;
    ~catalog_fd() { if (fd >= 0) ::close(fd); }
  };

#ifdef __linux__
  // Atomic desktops put /home at /var/home. Pin the OS-owned link itself and
  // open its two allowed target components without following any other link.
  inline int open_system_home_alias(int root) {
    const auto require_system_directory = [](int descriptor) {
      struct stat info {};
      if (descriptor < 0 || ::fstat(descriptor, &info) != 0)
        throw std::system_error(errno, std::generic_category(), "Catalog system directory");
      if (!S_ISDIR(info.st_mode) || info.st_uid != 0 || (info.st_mode & (S_IWGRP | S_IWOTH)))
        throw std::invalid_argument("Untrusted catalog system directory");
    };
    require_system_directory(root);
    catalog_fd link {::openat(root, "home", O_PATH | O_NOFOLLOW | O_CLOEXEC)};
    struct stat info {};
    if (link.fd < 0 || ::fstat(link.fd, &info) != 0)
      throw std::system_error(errno, std::generic_category(), "Catalog home link");
    if (!S_ISLNK(info.st_mode) || info.st_uid != 0 || info.st_nlink != 1)
      throw std::invalid_argument("Untrusted catalog home link");
    std::array<char, 16> target {};
    const auto length = ::readlinkat(link.fd, "", target.data(), target.size());
    if (length < 0) throw std::system_error(errno, std::generic_category(), "Catalog home link");
    const std::string_view destination(target.data(), static_cast<size_t>(length));
    if (destination != "var/home" && destination != "/var/home")
      throw std::invalid_argument("Unsupported catalog home link");
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    catalog_fd var {::openat(root, "var", flags)};
    require_system_directory(var.fd);
    catalog_fd home {::openat(var.fd, "home", flags)};
    require_system_directory(home.fd);
    const int result = home.fd;
    home.fd = -1;
    return result;
  }
#endif

  inline int open_catalog_path(const std::filesystem::path &path, bool directory) {
    if (!path.is_absolute() || path.filename().empty() || path != path.lexically_normal())
      throw std::invalid_argument("Invalid catalog location");
    catalog_fd current {::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (current.fd < 0) throw std::system_error(errno, std::generic_category(), "Catalog root");
    const auto relative = path.relative_path();
    for (auto it = relative.begin(); it != relative.end(); ++it) {
      const auto mode = directory || std::next(it) != relative.end() ? O_DIRECTORY : O_NONBLOCK;
      int next = ::openat(current.fd, it->c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | mode);
#ifdef __linux__
      if (next < 0 && (errno == ENOTDIR || errno == ELOOP) && it == relative.begin() &&
          *it == "home" && std::next(it) != relative.end()) {
        next = open_system_home_alias(current.fd);
      }
#endif
      if (next < 0) throw std::system_error(errno, std::generic_category(), "Catalog input");
      ::close(current.fd);
      current.fd = next;
    }
    const int result = current.fd;
    current.fd = -1;
    return result;
  }
  // The descriptor pins the directory for the entire operation.
  inline std::vector<std::string> catalog_directory_names_at(int directory, size_t limit) {
    std::vector<std::string> names;
    catalog_fd fd {::openat(directory,".",O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (fd.fd < 0) throw std::system_error(errno, std::generic_category(), "Catalog directory");
    struct stream { DIR *dir; ~stream() { if (dir) ::closedir(dir); } } entries {::fdopendir(fd.fd)};
    if (!entries.dir) throw std::system_error(errno, std::generic_category(), "Catalog directory");
    fd.fd = -1;
    errno = 0;
    while (auto *entry = ::readdir(entries.dir)) {
      std::string name(entry->d_name);
      if (name != "." && name != "..") {
        if (names.size() >= limit) throw std::invalid_argument("Launcher directory exceeds its entry limit");
        names.push_back(std::move(name));
      }
      errno = 0;
    }
    if (errno) throw std::system_error(errno, std::generic_category(), "Catalog directory");
    std::sort(names.begin(), names.end());
    return names;
  }

  inline std::string read_catalog_descriptor(int descriptor, size_t limit) {
    struct stat st {};
    if (::fstat(descriptor, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<uintmax_t>(st.st_size) > limit) throw std::runtime_error("Catalog input is unavailable or too large");
    std::string bytes;
    std::array<char,8192> buffer;
    for (;;) {
      const auto count = ::read(descriptor, buffer.data(), (std::min)(buffer.size(), limit + 1 - bytes.size()));
      if (count < 0 && errno == EINTR) continue;
      if (count < 0) throw std::system_error(errno, std::generic_category(), "Catalog input");
      if (!count) return bytes;
      bytes.append(buffer.data(),static_cast<size_t>(count));
      if (bytes.size() > limit) throw std::invalid_argument("Catalog file exceeds its byte limit");
    }
  }
#endif

  inline std::vector<std::string> catalog_directory_names(const std::filesystem::path &path, size_t limit) {
#ifndef _WIN32
    catalog_fd fd {open_catalog_path(path, true)};
    return catalog_directory_names_at(fd.fd,limit);
#else
    return {};
#endif
  }

  inline std::string read_catalog_file(const std::filesystem::path &file, size_t limit) {
    namespace fs = std::filesystem;
    if (!file.is_absolute() || file.filename().empty() || file != file.lexically_normal())
      throw std::invalid_argument("Invalid host catalog location");
#ifdef _WIN32
    const auto missing = [] { throw std::runtime_error("The host catalog file is unavailable or unsafe"); };
    std::string bytes;
    std::array<char, 8192> buffer;
    struct handles {
      std::vector<HANDLE> values;
      ~handles() { for (auto handle : values) CloseHandle(handle); }
    } held;
    fs::path path = file.root_path();
    for (const auto &part : file.relative_path()) {
      path /= part;
      const bool last = path == file;
      HANDLE handle = CreateFileW(path.c_str(), last ? GENERIC_READ : FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | (last ? 0 : FILE_FLAG_BACKUP_SEMANTICS), nullptr);
      if (handle == INVALID_HANDLE_VALUE) missing();
      held.values.push_back(handle);
      BY_HANDLE_FILE_INFORMATION info {};
      if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
          bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == last || (last && GetFileType(handle) != FILE_TYPE_DISK)) missing();
    }
    for (;;) {
      DWORD count = 0;
      const auto n = (std::min)(buffer.size(), limit + 1 - bytes.size());
      if (!ReadFile(held.values.back(), buffer.data(), static_cast<DWORD>(n), &count, nullptr)) missing();
      if (!count) break;
      bytes.append(buffer.data(), count);
      if (bytes.size() > limit) throw std::invalid_argument("Catalog file exceeds its byte limit");
    }
    return bytes;
#else
    catalog_fd current {open_catalog_path(file, false)};
    return read_catalog_descriptor(current.fd,limit);
#endif
  }
}  // namespace library_catalog
