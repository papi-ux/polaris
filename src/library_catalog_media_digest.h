// Verify the canonical Artwork Studio file before attaching a separate credit receipt.
#pragma once

#include "library_catalog.h"
#include <ctime>
#ifdef __linux__
#include <linux/magic.h>
#include <sys/vfs.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#endif

namespace library_catalog {
#if defined(__linux__) || defined(__APPLE__)
  struct media_generation {
    dev_t device;
    ino_t inode;
    off_t size;
    time_t modified, changed;
    long modified_ns, changed_ns;
    bool operator==(const media_generation &) const = default;
  };

  inline media_generation media_stat(int fd, std::uintmax_t limit) {
    struct stat st {};
    require(::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
            static_cast<std::uintmax_t>(st.st_size) <= limit, "Saved artwork is unavailable");
#ifdef __APPLE__
    const auto m = st.st_mtimespec, c = st.st_ctimespec;
#else
    const auto m = st.st_mtim, c = st.st_ctim;
#endif
    return {st.st_dev, st.st_ino, st.st_size, m.tv_sec, c.tv_sec, m.tv_nsec, c.tv_nsec};
  }

  inline bool cacheable_media_generation(int fd, const media_generation &version) {
    if (!version.inode || !version.changed_ns) return false;
    struct statfs volume {};
    if (::fstatfs(fd, &volume) != 0) return false;
#ifdef __linux__
    if (volume.f_type != BTRFS_SUPER_MAGIC && volume.f_type != EXT4_SUPER_MAGIC &&
        volume.f_type != XFS_SUPER_MAGIC && volume.f_type != TMPFS_MAGIC) return false;
    timespec tick {};
    // Even local filesystems can stamp two writes in the same kernel clock tick.
    // Only memoize a generation once that tick has actually passed.
    if (::clock_gettime(CLOCK_REALTIME_COARSE, &tick) != 0) return false;
    return tick.tv_sec > version.changed || (tick.tv_sec == version.changed && tick.tv_nsec > version.changed_ns);
#else
    return std::string_view(volume.f_fstypename) == "apfs" && std::time(nullptr) > version.changed + 1;
#endif
  }
#endif

  inline std::string media_content_digest(const fs::path &file, std::uintmax_t limit) {
#if defined(__linux__) || defined(__APPLE__)
    struct slot {
      std::mutex mutex;
      fs::path path;
      media_generation generation {};
      std::string sha256;
    };
    // At most 128 paths and digests. Readers of the same file share a cold hash.
    // The receipt itself is always reread. No image data or attribution is cached.
    static std::array<slot, 128> slots;
    auto &cached = slots[fs::hash_value(file) % slots.size()];
    std::lock_guard lock(cached.mutex);
    catalog_fd opened {open_catalog_path(file, false)};
    const auto before = media_stat(opened.fd, limit);
    const bool cacheable = cacheable_media_generation(opened.fd, before);
    if (cacheable && cached.path == file && cached.generation == before) return cached.sha256;

    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    require(ctx && EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) == 1, "Cannot verify saved artwork");
    std::array<unsigned char, 64 * 1024> buffer;
    std::uintmax_t total = 0;
    for (;;) {
      const auto count = ::read(opened.fd, buffer.data(), buffer.size());
      if (count < 0 && errno == EINTR) continue;
      require(count >= 0, "Cannot read saved artwork");
      if (!count) break;
      total += static_cast<std::uintmax_t>(count);
      require(total <= limit && EVP_DigestUpdate(ctx.get(), buffer.data(), count) == 1, "Cannot verify saved artwork");
    }
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    require(EVP_DigestFinal_ex(ctx.get(), hash, &length) == 1, "Cannot verify saved artwork");
    // Reopen the named path after hashing the pinned descriptor. A rename cannot
    // associate the previous inode's bytes with a replacement at the same path.
    catalog_fd named {open_catalog_path(file, false)};
    require(total == static_cast<std::uintmax_t>(before.size) && media_stat(opened.fd, limit) == before &&
            media_stat(named.fd, limit) == before, "Saved artwork changed during verification");
    const auto sha = hex(hash, length);
    if (cacheable) {
      cached.path = file;
      cached.generation = before;
      cached.sha256 = sha;
    }
    return sha;
#else
    // Use the exact bounded content on platforms without this change identity.
    return digest(read_catalog_file(file, limit));
#endif
  }
}
