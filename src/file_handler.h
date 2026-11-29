/**
 * @file file_handler.h
 * @brief Declarations for file handling functions.
 */
#pragma once

// standard includes
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

/**
 * @brief Responsible for file handling functions.
 */
namespace file_handler {
  /**
   * @brief A bounded byte range read from the end of a file.
   *
   * Offsets describe the half-open byte range `[start_offset, end_offset)` in
   * the file snapshot used for the read. `truncated` is true when bytes before
   * `start_offset` were omitted.
   */
  struct tail_result_t {
    std::string content;
    std::uintmax_t start_offset {0};
    std::uintmax_t end_offset {0};
    bool truncated {false};
  };

  /**
   * @brief Get the parent directory of a file or directory.
   * @param path The path of the file or directory.
   * @return The parent directory.
   * @examples
   * std::string parent_dir = get_parent_directory("path/to/file");
   * @examples_end
   */
  std::string get_parent_directory(const std::string &path);

  /**
   * @brief Make a directory.
   * @param path The path of the directory.
   * @return `true` on success, `false` on failure.
   * @examples
   * bool dir_created = make_directory("path/to/directory");
   * @examples_end
   */
  bool make_directory(const std::string &path);

  /// Create missing state-directory components with mode 0700. Existing
  /// directories keep their permissions; private_state_file validates them.
  bool make_private_directory(const std::filesystem::path &path, std::error_code &error);
  void make_private_directory(const std::filesystem::path &path);

  /**
   * @brief Seed a writable user file from a packaged template, only if absent.
   * Existing files are left untouched. The source is never modified.
   * @return true when a new file was copied, false if the destination exists.
   * @throws std::filesystem::filesystem_error when copying or permissions fail.
   */
  bool seed_user_file(const std::filesystem::path &source, const std::filesystem::path &destination);

  /**
   * @brief Read a file to string.
   * @param path The path of the file.
   * @return The contents of the file.
   * @examples
   * std::string contents = read_file("path/to/file");
   * @examples_end
   */
  std::string read_file(const char *path);

  /**
   * @brief Read at most `max_bytes` from the end of a file.
   * @param path The path of the file.
   * @param max_bytes The maximum number of bytes to return. Must be non-zero.
   * @return The binary-safe tail content and its byte offsets. Missing or
   * unreadable files return an empty result.
   * @throws std::invalid_argument when `max_bytes` is zero.
   */
  tail_result_t read_file_tail(const char *path, std::size_t max_bytes);

  /**
   * @brief Writes a file.
   * @param path The path of the file.
   * @param contents The contents to write.
   * @return ``0`` on success, ``-1`` on failure.
   * @examples
   * int write_status = write_file("path/to/file", "file contents");
   * @examples_end
   */
  int write_file(const char *path, const std::string_view &contents);

  /// What stops write_file from rewriting a file in place, as far as the file itself shows.
  struct write_obstacle_t {
    bool is_link = false;  ///< the path is a symbolic link
    std::filesystem::path link_target;  ///< where the link points, made absolute; empty for a regular file
    bool owner_writable = true;  ///< the file, or the link's target, carries its owner's write bit
  };

  /**
   * @brief Name the case that keeps a file from being rewritten in place, with its path.
   * @details write_file opens the existing path and follows links, so two cases stop it on a host:
   *          a regular file without its owner's write bit, and a link whose target is read-only,
   *          as a library a Home Manager configuration links into the Nix store is. Pure, so the
   *          wording is testable for any path.
   * @return One plain sentence naming the case and the path, or empty when the file shows neither.
   */
  std::string unwritable_file_reason(const std::filesystem::path &path, const write_obstacle_t &obstacle);

  /// The same, read from the file as it is on disk now. Empty when it cannot be read.
  std::string unwritable_file_reason(const std::filesystem::path &path);
}  // namespace file_handler
