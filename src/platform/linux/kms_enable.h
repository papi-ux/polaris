/**
 * @file src/platform/linux/kms_enable.h
 * @brief Turn DRM/KMS capture on for the account that streams, but only once its session can use it.
 *
 * --enable-kms points the polaris user service at the packaged helper, and only members of the
 * polaris-kms group may execute that helper. A user service runs with the groups its service
 * manager started with, and the manager started at login. So on the run that adds the account to
 * the group, and on every run until the account logs in again, a drop-in pointing at the helper
 * leaves a service that cannot start at all: systemd reports status=203/EXEC and nothing else
 * explains it. Host setup therefore reads the groups the running `systemd --user` really holds.
 * Until the group is among them it parks the drop-in under a name systemd ignores, leaves the
 * capture the host has now exactly as it is, and says what finishes the job.
 *
 * Everything outside this process that the decision reads or changes arrives through host_t, so
 * the tests stand in for /proc, the account database, setcap and the home directory.
 */
#pragma once

#include "input/input_group_access.h"
#include "stream_display_policy.h"
#include "user_unit_override.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <grp.h>
#include <pwd.h>
#include <sys/xattr.h>

namespace platf::kms_enable {
  /// What /proc/<pid>/status says about whose a process is and which groups the kernel checks for it.
  struct process_status_t {
    std::string name;  ///< the Name: line, the command the kernel knows the process by
    std::optional<std::uint32_t> real_uid;  ///< the first Uid: value
    std::optional<std::uint32_t> fs_gid;  ///< the last Gid: value, which the kernel checks for file access
    std::vector<std::uint32_t> groups;  ///< the Groups: line, the supplementary groups

    bool holds(std::uint32_t gid) const {
      return fs_gid == gid || std::find(groups.begin(), groups.end(), gid) != groups.end();
    }
  };

  /// Whitespace separated decimal ids. A word that is not one is skipped rather than guessed at.
  inline std::vector<std::uint32_t> parse_ids(std::string_view text) {
    std::vector<std::uint32_t> ids;
    while (!text.empty()) {
      const auto start = text.find_first_not_of(" \t");
      if (start == std::string_view::npos) {
        break;
      }
      text.remove_prefix(start);
      const auto end = text.find_first_of(" \t");
      const auto word = text.substr(0, end);
      std::uint32_t id = 0;
      const auto [last, err] = std::from_chars(word.data(), word.data() + word.size(), id);
      if (err == std::errc() && last == word.data() + word.size()) {
        ids.push_back(id);
      }
      if (end == std::string_view::npos) {
        break;
      }
      text.remove_prefix(end);
    }
    return ids;
  }

  inline process_status_t parse_process_status(std::string_view status) {
    process_status_t out;
    while (!status.empty()) {
      const auto newline = status.find('\n');
      const auto line = status.substr(0, newline);
      status.remove_prefix(newline == std::string_view::npos ? status.size() : newline + 1);
      const auto colon = line.find(':');
      if (colon == std::string_view::npos) {
        continue;
      }
      const auto key = line.substr(0, colon);
      const auto value = line.substr(colon + 1);
      if (key == "Name") {
        out.name = std::string {user_unit::trim_view(value)};
      } else if (key == "Uid") {
        if (const auto ids = parse_ids(value); !ids.empty()) {
          out.real_uid = ids.front();
        }
      } else if (key == "Gid") {
        // real, effective, saved, filesystem
        if (const auto ids = parse_ids(value); ids.size() == 4) {
          out.fs_gid = ids.back();
        }
      } else if (key == "Groups") {
        out.groups = parse_ids(value);
      }
    }
    return out;
  }

  /// Whether a NUL separated command line is a per-account service manager, `systemd --user`.
  inline bool is_user_manager_cmdline(std::string_view cmdline) {
    bool first = true;
    while (!cmdline.empty()) {
      const auto end = cmdline.find('\0');
      const auto arg = cmdline.substr(0, end);
      if (!first && arg == "--user") {
        return true;
      }
      first = false;
      if (end == std::string_view::npos) {
        break;
      }
      cmdline.remove_prefix(end + 1);
    }
    return false;
  }

  inline std::optional<std::string> read_small_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return std::nullopt;
    }
    return std::string {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  /// Whether a group file has a line defining exactly this group: its whole name, then a colon.
  inline bool group_file_defines(std::string_view text, std::string_view group) {
    while (!text.empty()) {
      const auto end = text.find('\n');
      const auto line = text.substr(0, end);
      if (line.size() > group.size() && line.starts_with(group) && line[group.size()] == ':') {
        return true;
      }
      if (end == std::string_view::npos) {
        break;
      }
      text.remove_prefix(end + 1);
    }
    return false;
  }

  /// Every line of a group file that defines exactly this group, in the order the file has them.
  inline std::vector<std::string> group_file_lines(std::string_view text, std::string_view group) {
    std::vector<std::string> lines;
    while (!text.empty()) {
      const auto end = text.find('\n');
      const auto line = text.substr(0, end);
      if (line.size() > group.size() && line.starts_with(group) && line[group.size()] == ':') {
        lines.emplace_back(line);
      }
      if (end == std::string_view::npos) {
        break;
      }
      text.remove_prefix(end + 1);
    }
    return lines;
  }

  /// The accounts a group line names as members: its fourth field, split at commas.
  inline std::vector<std::string> group_line_members(std::string_view line) {
    for (int field = 0; field < 3; ++field) {
      const auto colon = line.find(':');
      if (colon == std::string_view::npos) {
        return {};
      }
      line.remove_prefix(colon + 1);
    }
    std::vector<std::string> members;
    while (!line.empty()) {
      const auto comma = line.find(',');
      const auto name = user_unit::trim_view(line.substr(0, comma));
      if (!name.empty()) {
        members.emplace_back(name);
      }
      if (comma == std::string_view::npos) {
        break;
      }
      line.remove_prefix(comma + 1);
    }
    return members;
  }

  /**
   * @brief Whether a name can be the account half of a userdb membership file name.
   *
   * The name becomes part of a path written as root, so a slash, a colon (which separates the two
   * halves), whitespace or a control character, "." and "..", and a name of digits alone, which
   * systemd reads as an id, are refused rather than written.
   */
  inline bool membership_name_ok(std::string_view name) {
    if (name.empty() || name.size() > 256 || name == "." || name == ".." || name.front() == '-') {
      return false;
    }
    if (std::all_of(name.begin(), name.end(), [](char c) {
          return c >= '0' && c <= '9';
        })) {
      return false;
    }
    return std::none_of(name.begin(), name.end(), [](char c) {
      const auto byte = static_cast<unsigned char>(c);
      return c == '/' || c == ':' || byte <= ' ' || byte == 0x7f;
    });
  }

  /// One service of an nsswitch.conf line and what glibc does after each answer from it.
  struct nss_service_t {
    std::string name;
    bool return_on[4] = {true, false, false, false};  ///< SUCCESS, NOTFOUND, UNAVAIL, TRYAGAIN: glibc's defaults
  };

  /// One database's line of nsswitch.conf as glibc reads it.
  struct nss_line_t {
    std::string text;  ///< the line as written, to name it in a message
    std::vector<nss_service_t> services;
    bool parsed = true;  ///< glibc refused its [STATUS=action] syntax
  };

  /**
   * @brief Read one database's line of nsswitch.conf the way glibc 2.44 does (nss/nss_database.c, nss/nss_action_parse.c).
   *
   * The database name runs to whitespace or a colon, so a line that starts with # names no database.
   * A later line for the same database replaces an earlier one. Services run to whitespace or "[",
   * and a bracket sets actions for the service before it: "STATUS=action", spaces allowed around the
   * "=", or "!STATUS=action" for every status but that one. glibc 2.32 cut every line at its first
   * #; 2.33 and later, Fedora 45's 2.44 included, do not, so a # later in a line reads as a service.
   */
  inline std::optional<nss_line_t> nss_database_line(std::string_view text, std::string_view database) {
    std::optional<nss_line_t> found;
    const auto is_space = [](char c) {
      return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
    };
    while (!text.empty()) {
      const auto end = text.find('\n');
      std::string_view line = text.substr(0, end);
      text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
      std::size_t at = 0;
      while (at < line.size() && is_space(line[at])) {
        ++at;
      }
      const auto name_start = at;
      while (at < line.size() && !is_space(line[at]) && line[at] != ':') {
        ++at;
      }
      if (line.substr(name_start, at - name_start) != database || at == name_start) {
        continue;
      }
      while (at < line.size() && (is_space(line[at]) || line[at] == ':')) {
        ++at;
      }
      nss_line_t parsed;
      parsed.text = std::string {user_unit::trim_view(line)};
      while (true) {
        while (at < line.size() && is_space(line[at])) {
          ++at;
        }
        if (at >= line.size()) {
          break;
        }
        const auto service_start = at;
        while (at < line.size() && !is_space(line[at]) && line[at] != '[') {
          ++at;
        }
        if (at == service_start) {
          parsed.parsed = false;  // a bracket with no service before it
          break;
        }
        nss_service_t service;
        service.name = std::string {line.substr(service_start, at - service_start)};
        while (at < line.size() && is_space(line[at])) {
          ++at;
        }
        if (at < line.size() && line[at] == '[') {
          ++at;
          bool closed = false;
          while (parsed.parsed) {
            while (at < line.size() && is_space(line[at])) {
              ++at;
            }
            if (at >= line.size()) {
              parsed.parsed = false;
              break;
            }
            if (line[at] == ']') {
              ++at;
              closed = true;
              break;
            }
            const bool negate = line[at] == '!';
            at += negate ? 1 : 0;
            const auto word_start = at;
            while (at < line.size() && !is_space(line[at]) && line[at] != '=' && line[at] != ']') {
              ++at;
            }
            const auto status_word = line.substr(word_start, at - word_start);
            while (at < line.size() && is_space(line[at])) {
              ++at;
            }
            if (at >= line.size() || line[at] != '=') {
              parsed.parsed = false;
              break;
            }
            ++at;
            while (at < line.size() && is_space(line[at])) {
              ++at;
            }
            const auto action_start = at;
            while (at < line.size() && !is_space(line[at]) && line[at] != '=' && line[at] != ']') {
              ++at;
            }
            const auto action_word = line.substr(action_start, at - action_start);
            const auto same = [](std::string_view a, std::string_view b) {
              return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                       return (x >= 'a' && x <= 'z' ? x - 32 : x) == (y >= 'a' && y <= 'z' ? y - 32 : y);
                     });
            };
            int status = -1;
            for (int s = 0; s < 4; ++s) {
              static constexpr std::string_view names[] = {"SUCCESS", "NOTFOUND", "UNAVAIL", "TRYAGAIN"};
              if (same(status_word, names[s])) {
                status = s;
              }
            }
            const bool is_return = same(action_word, "RETURN");
            if (status < 0 || (!is_return && !same(action_word, "CONTINUE") && !same(action_word, "MERGE"))) {
              parsed.parsed = false;
              break;
            }
            if (negate) {
              const bool kept = service.return_on[status];
              for (auto &each : service.return_on) {
                each = is_return;
              }
              service.return_on[status] = kept;
            } else {
              service.return_on[status] = is_return;
            }
          }
          if (!closed) {
            parsed.parsed = false;
          }
        }
        parsed.services.push_back(std::move(service));
        if (!parsed.parsed) {
          break;
        }
      }
      found = std::move(parsed);
    }
    return found;
  }

  /**
   * @brief Why login would not give an account a layered package's group through systemd's userdb; empty when it would.
   *
   * Login builds the group list with initgroups (glibc 2.44, nss/initgroups.c). It walks the
   * initgroups line when nsswitch.conf has one and the group line otherwise, files alone when there
   * is neither. On the group line glibc goes on after a service that found groups, for
   * compatibility; on an initgroups line it stops there, and files finds groups for every account
   * that /etc/group puts in any group, wheel included. Any line can also stop before systemd on an
   * explicit [STATUS=return]. And the group itself, which an rpm-ostree host keeps in
   * /usr/lib/group, only resolves through altfiles on the group line, which nss-systemd needs too.
   * The message names the line that decided.
   *
   * @param nsswitch /etc/nsswitch.conf as read; nothing when it could not be read.
   */
  inline std::string userdb_nss_problem(const std::optional<std::string> &nsswitch) {
    if (!nsswitch) {
      return "/etc/nsswitch.conf could not be read, and without it login reads groups from files alone and\n"
             "never asks systemd.";
    }
    static constexpr std::string_view status_names[] = {"SUCCESS", "NOTFOUND", "UNAVAIL", "TRYAGAIN"};
    const auto group = nss_database_line(*nsswitch, "group");
    const auto initgroups = nss_database_line(*nsswitch, "initgroups");
    for (const auto *line : {&group, &initgroups}) {
      if (*line && !(*line)->parsed) {
        return "glibc cannot read this line of /etc/nsswitch.conf:\n  " + (*line)->text;
      }
    }
    const auto &decides = initgroups ? initgroups : group;
    if (!decides) {
      return "/etc/nsswitch.conf has no group line, so login reads groups from files alone and never asks\n"
             "systemd.";
    }
    const auto &services = decides->services;
    const auto systemd = std::find_if(services.begin(), services.end(), [](const nss_service_t &s) {
      return s.name == "systemd";
    });
    if (systemd == services.end()) {
      return "This line of /etc/nsswitch.conf decides an account's groups at login, and it does not name systemd:\n"
             "  " +
             decides->text;
    }
    for (auto it = services.begin(); it != systemd; ++it) {
      if (initgroups && it->return_on[0]) {
        return "This line of /etc/nsswitch.conf decides an account's groups at login, and it stops at " + it->name + " for any\n"
               "account " +
               it->name + " already puts in a group, before systemd is asked:\n"
                          "  " +
               decides->text;
      }
      for (int s = 1; s < 4; ++s) {
        if (it->return_on[s]) {
          return "This line of /etc/nsswitch.conf decides an account's groups at login, and it can stop at " + it->name + " (" +
                 std::string {status_names[s]} + "=return) before systemd is asked:\n"
                                                   "  " +
                 decides->text;
        }
      }
    }
    const auto altfiles = group ? std::find_if(group->services.begin(), group->services.end(), [](const nss_service_t &s) {
                                    return s.name == "altfiles";
                                  }) :
                                  std::vector<nss_service_t>::const_iterator {};
    if (!group || altfiles == group->services.end()) {
      return "The group line of /etc/nsswitch.conf does not name altfiles, which is what reads /usr/lib/group, so the\n"
             "polaris-kms group the package keeps there does not resolve without a line in /etc/group:\n"
             "  " +
             (group ? group->text : std::string {"(no group line)"});
    }
    for (auto it = group->services.begin(); it != altfiles; ++it) {
      if (it->return_on[1] || it->return_on[2]) {
        return "The group line of /etc/nsswitch.conf can stop at " + it->name + " before altfiles, which is what reads\n"
               "/usr/lib/group, so the polaris-kms group does not resolve without a line in /etc/group:\n"
               "  " +
               group->text;
      }
    }
    return {};
  }

  /**
   * @brief Whether a file carries a capability set.
   *
   * setcap stores it as the security.capability extended attribute, so the kernel answers directly.
   * libcap would too, but it is only linked into builds with DRM support, and `setcap -r` cannot
   * answer it: on a binary that never had one it exits 1 with "has no capability to remove", which
   * in a summary of what was undone reads as a failure rather than as nothing to undo.
   */
  inline bool file_holds_capability(const std::filesystem::path &path) {
    return getxattr(path.c_str(), "security.capability", nullptr, 0) >= 0;
  }

  /**
   * @brief Whether the account database puts an account in a group, which is what its next login gets.
   *
   * Asked the way login asks it: the account's whole group list from getgrouplist, which consults
   * every source nsswitch.conf names. A group's own member list misses a membership systemd's userdb
   * gives, which is the only way to join a layered package's group on an rpm-ostree host.
   */
  inline bool user_in_group(const std::string &user, const char *group_name) {
    const auto *gr = getgrnam(group_name);
    if (!gr) {
      return false;
    }
    const gid_t wanted = gr->gr_gid;  // copied at once: the next lookup reuses the same buffer
    const auto *pw = getpwnam(user.c_str());
    if (!pw) {
      return false;
    }
    const gid_t primary = pw->pw_gid;
    if (primary == wanted) {
      return true;
    }
    std::vector<gid_t> groups(64);
    // glibc says how many it needs when the list is too short; the bound only stops a list that keeps growing.
    for (int attempt = 0; attempt < 8; ++attempt) {
      int count = static_cast<int>(groups.size());
      if (getgrouplist(user.c_str(), primary, groups.data(), &count) >= 0) {
        groups.resize(static_cast<std::size_t>(count));
        return std::find(groups.begin(), groups.end(), wanted) != groups.end();
      }
      groups.resize(std::max<std::size_t>(static_cast<std::size_t>(count), groups.size() * 2));
    }
    return false;
  }

  /// Where the account's running service manager stands with a group.
  enum class session_group_e {
    live,  ///< the manager holds the group, so a service it starts can execute the helper
    not_live,  ///< it runs without the group, which only a new login brings in
    no_manager,  ///< no manager runs for the account, so nothing here can say what the next one holds
  };

  /**
   * @brief Whether the account's `systemd --user` holds a group, read from /proc.
   *
   * The account database answers what the next login will hold. The kernel checks what the running
   * manager holds, and every user service, Polaris included, inherits exactly that.
   *
   * @param proc_root /proc, or a stand in for it.
   */
  inline session_group_e user_manager_group(const std::filesystem::path &proc_root, std::uint32_t uid, std::uint32_t gid) {
    bool found = false;
    bool all_hold = true;
    std::error_code ec;
    for (std::filesystem::directory_iterator it {proc_root, ec}, end; !ec && it != end; it.increment(ec)) {
      const auto pid = it->path().filename().string();
      if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](char c) {
            return c >= '0' && c <= '9';
          })) {
        continue;
      }
      // A process can exit between listing and reading, which just means it is not the manager.
      const auto status_text = read_small_file(it->path() / "status");
      if (!status_text) {
        continue;
      }
      const auto status = parse_process_status(*status_text);
      if (status.name != "systemd" || status.real_uid != uid) {
        continue;
      }
      const auto cmdline = read_small_file(it->path() / "cmdline");
      if (!cmdline || !is_user_manager_cmdline(*cmdline)) {
        continue;
      }
      found = true;
      all_hold = all_hold && status.holds(gid);
    }
    if (!found) {
      return session_group_e::no_manager;
    }
    return all_hold ? session_group_e::live : session_group_e::not_live;
  }

  /// What the account's polaris user service runs now, measured against one binary.
  enum class service_run_e {
    other,  ///< it runs something else, or nothing
    runs,  ///< it runs that binary, the file on disk now
    runs_replaced,  ///< it runs a copy of that binary that an update has since replaced on disk
  };

  /**
   * @brief What a process of the account's polaris user service runs now, read from /proc.
   *
   * Only the service's own cgroup counts, so a Polaris started from the desktop, which runs under a
   * unit of its own and never reads the drop-in, is not the service. The kernel names a binary that
   * was replaced after it started "<path> (deleted)": the service still runs the helper, but an
   * older copy of it, which only a restart replaces.
   *
   * @param proc_root /proc, or a stand in for it.
   */
  inline service_run_e user_service_running(const std::filesystem::path &proc_root, std::uint32_t uid, const std::filesystem::path &binary) {
    const auto replaced = binary.string() + " (deleted)";
    bool saw_replaced = false;
    std::error_code ec;
    for (std::filesystem::directory_iterator it {proc_root, ec}, end; !ec && it != end; it.increment(ec)) {
      const auto pid = it->path().filename().string();
      if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](char c) {
            return c >= '0' && c <= '9';
          })) {
        continue;
      }
      // A process can exit between listing and reading, which just means it is not the service.
      const auto status_text = read_small_file(it->path() / "status");
      if (!status_text || parse_process_status(*status_text).real_uid != uid) {
        continue;
      }
      const auto cgroup = read_small_file(it->path() / "cgroup");
      if (!cgroup || !user_unit::in_polaris_service(*cgroup)) {
        continue;
      }
      std::error_code link_ec;
      const auto exe = std::filesystem::read_symlink(it->path() / "exe", link_ec);
      if (link_ec) {
        continue;
      }
      if (exe == binary) {
        return service_run_e::runs;
      }
      saw_replaced = saw_replaced || exe.string() == replaced;
    }
    return saw_replaced ? service_run_e::runs_replaced : service_run_e::other;
  }

  /**
   * @brief The last line of a run that turned DRM/KMS capture on, for the capture polaris.conf sets.
   *
   * The helper only gives Polaris the capability. A host whose capture goes another way gives it up
   * at startup, or never asks for KMS, and "DRM/KMS capture is on" sent someone to look for KMS in a
   * stream that was never going to use it.
   *
   * @param capture The capture polaris.conf sets, as written; nothing when it could not be read.
   */
  inline std::string capture_line(const std::optional<std::string> &capture) {
    const std::string on = "DRM/KMS capture is on, and an update cannot take it away again.\n";
    if (!capture) {
      return on;
    }
    const auto canonical = stream_display_policy::canonical_capture_backend(*capture);
    if (canonical == "kms") {
      return on;
    }
    std::string text = "The helper is ready, and an update cannot take it away again. But ";
    if (canonical.empty()) {
      text += "polaris.conf leaves capture on\n"
              "Autodetect, which uses KMS only when its search reaches it, and passes over it in Mirror\n"
              "Desktop and Desktop Takeover, where Polaris starts without capabilities.";
    } else if (canonical == "portal") {
      text += "polaris.conf sets capture = " + *capture + ",\n"
              "and for that Polaris gives the capability up at startup, because the portal and KWin refuse\n"
              "a program that holds it.";
    } else {
      text += "polaris.conf sets capture = " + *capture + ",\n"
              "so Polaris captures through that and not through KMS.";
    }
    // Choosing a stream mode in Settings writes capture too, Mirror Desktop the portal, so a KMS
    // chosen first does not survive the mode.
    text += " To capture through KMS, set capture = kms (Force a Specific\n"
            "Capture Method under Settings, Advanced, after choosing the stream mode, which sets capture\n"
            "too) and restart Polaris.\n";
    return text;
  }

  /**
   * @brief What turning DRM/KMS capture on means for Host Virtual Display on KDE Plasma.
   *
   * There Host Virtual Display gets its screen from KWin, which withholds its screencast protocol
   * from a program holding this capability. Polaris gives the capability up at startup only for the
   * settings the portal capability policy names, so a host that keeps it gets no KWin screen. Host
   * setup cannot tell which desktop the account uses, so this says when it applies rather than
   * claiming it always does. Capture through the portal or KWin already gives the capability up,
   * and capture_line says so.
   *
   * @param capture The capture polaris.conf sets, as written; nothing when it could not be read.
   */
  inline std::string kwin_virtual_display_note(const std::optional<std::string> &capture) {
    if (capture && stream_display_policy::canonical_capture_backend(*capture) == "portal") {
      return {};
    }
    return "On KDE Plasma, Host Virtual Display gets its screen from KWin, and KWin withholds its screencast\n"
           "protocol from a program that holds this capability. Polaris gives the capability up at startup\n"
           "when linux_virtual_display_backend = kwin and capture is Autodetect or portal; with capture = kms\n"
           "it keeps it, and Host Virtual Display on KWin then gets no screen.\n";
  }

  /**
   * @brief Whether the account's service manager outlives its logins.
   *
   * Lingering keeps it running from boot to shutdown, so logging out and back in does not restart
   * it, and only a reboot brings a new group in. Headless boot turns lingering on, but so does
   * `loginctl enable-linger` for any other user service, so the file systemd keeps is what counts,
   * together with a headless boot this same run turns on after DRM/KMS setup.
   *
   * @param linger_dir /var/lib/systemd/linger, or a stand in for it.
   * @param enabling_headless_boot This run also turns headless boot on, and lingering with it.
   */
  inline bool lingers(const std::filesystem::path &linger_dir, std::string_view account, bool enabling_headless_boot) {
    if (enabling_headless_boot) {
      return true;
    }
    std::error_code ec;
    return std::filesystem::exists(linger_dir / std::string {account}, ec);
  }

  /// The account the polaris user service runs as.
  struct account_t {
    std::string name;
    std::filesystem::path home;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
  };

  /// Everything outside this process that turning DRM/KMS capture on reads or changes.
  struct host_t {
    std::filesystem::path helper {user_unit::packaged_kms_helper};
    std::filesystem::path runtime_copy {user_unit::guide_runtime_copy};
    std::function<bool(const std::filesystem::path &)> holds_capability;
    std::function<bool(const account_t &)> in_group;  ///< the account database says it is a member
    std::function<session_group_e(const account_t &)> session_group;
    std::function<bool(const std::string &description, const std::string &command)> run;
    std::function<void(const std::filesystem::path &, const account_t &)> hand_to;  ///< chown to the account
    /// Lingering keeps the account's service manager running from boot to shutdown; unset means no.
    std::function<bool(const account_t &)> lingering;
    /// What the account's polaris user service runs now; unset means other, which keeps the reload steps.
    std::function<service_run_e(const account_t &, const std::filesystem::path &)> service_running;
    /// The capture the account's polaris.conf sets, as written; nothing when it cannot be read.
    std::function<std::optional<std::string>(const account_t &)> configured_capture;
    /// Whether the host booted an ostree image, whose /usr/lib/group holds the groups of layered packages; unset means no.
    std::function<bool()> ostree_booted;
    std::filesystem::path group_file {"/etc/group"};
    std::filesystem::path gshadow_file {"/etc/gshadow"};
    std::filesystem::path image_group_file {"/usr/lib/group"};
    /// systemd's userdb drop-in directory, where a <user>:<group>.membership file puts an account in a group.
    std::filesystem::path userdb_dir {"/etc/userdb"};
    /// /etc/nsswitch.conf as read; nothing when it cannot be read, and unset reads as nothing.
    std::function<std::optional<std::string>()> nsswitch;
    /// chown root:root, for a file host setup writes outside any home.
    std::function<bool(const std::filesystem::path &)> own_by_root;
    /// An account whose primary group has this id, which groupdel refuses to remove; unset means none.
    std::function<std::optional<std::string>(std::uint32_t gid)> primary_group_of;
    /// Whether an account of this name exists; unset means every name does.
    std::function<bool(const std::string &name)> account_exists;
  };

  /**
   * @brief How the polaris-kms group stands on an rpm-ostree host, where it belongs to a layered package.
   *
   * There the package's sysusers file puts the group in /usr/lib/group, and rpm-ostree builds it
   * again on every change it applies. It copies the live /etc/group into the new tree's
   * /usr/lib/group before it runs systemd-sysusers there, and sysusers creates no group it can
   * already look up. So a polaris-kms line in /etc/group, with or without members, keeps the group
   * out of the file rpm-ostree reads when it sets the helper's owner, and every change fails, system
   * updates included, with "Could not find group 'polaris-kms' in group file". A group the image
   * itself ships is in that file anyway, which is why a copied line is harmless for those.
   */
  struct image_group_t {
    bool layered = false;  ///< an ostree host whose /usr/lib/group defines the group
    std::vector<std::string> etc_lines;  ///< the group's lines in /etc/group, any one of which stops rpm-ostree

    bool blocks_rpm_ostree() const {
      return layered && !etc_lines.empty();
    }
  };

  /// Read how the group stands; on every host that is not ostree, or does not define it in /usr/lib/group, it is not layered.
  inline image_group_t image_group_state(const host_t &host) {
    image_group_t state;
    if (!host.ostree_booted || !host.ostree_booted()) {
      return state;
    }
    const std::string group {user_unit::kms_group};
    const auto image = read_small_file(host.image_group_file);
    state.layered = image && group_file_defines(*image, group);
    if (state.layered) {
      if (const auto etc = read_small_file(host.group_file)) {
        state.etc_lines = group_file_lines(*etc, group);
      }
    }
    return state;
  }

  /// The file that gives an account the polaris-kms group through systemd's userdb.
  inline std::filesystem::path membership_file(const host_t &host, std::string_view account) {
    return host.userdb_dir / (std::string {account} + ':' + std::string {user_unit::kms_group} + ".membership");
  }

  enum class result_e {
    failed,  ///< refused or broke off; refusal says why, and summary what was done before that
    unchanged,  ///< DRM/KMS capture was left as it was
    on,  ///< the service runs the helper from its next restart
    parked,  ///< the drop-in waits under a name systemd ignores until the account logs in again
    off,  ///< DRM/KMS capture was taken off
  };

  struct outcome_t {
    result_e result = result_e::failed;
    std::string summary;  ///< what was done and what is left to do, for the end of the run
    std::string refusal;  ///< why nothing more was done, to print at once
    bool copy_refreshed = false;  ///< the guide's copy was rewritten from the running binary
  };

  /**
   * @brief What to print at once when a DRM/KMS step failed: why it stopped, then what it had changed.
   *
   * A step can fail after it already changed the service, and the end of the run, where the summary
   * would go, is never reached once host setup has failed. A drop-in written or a copy removed that
   * nobody is told about is a service that runs something else after its next reload.
   */
  inline std::string failure_report(const outcome_t &outcome) {
    auto text = outcome.refusal;
    if (!outcome.summary.empty()) {
      text += "Before that, host setup had already done this:\n" + outcome.summary;
    }
    return text;
  }

  inline std::filesystem::path drop_in_dir(const account_t &account) {
    return account.home / ".config/systemd/user/polaris.service.d";
  }

  inline std::string drop_in_body(const std::filesystem::path &helper) {
    return "[Service]\n"
           "ExecStart=\n"
           "ExecStart=" +
           helper.string() + '\n';
  }

  inline constexpr std::string_view active_header =
    "# Written by polaris --setup-host --enable-kms. Remove it with --disable-kms.\n";

  inline constexpr std::string_view parked_header =
    "# Parked by polaris --setup-host, so systemd ignores it: the polaris-kms group was not live in\n"
    "# this account's session yet, and a service cannot execute the helper without it. After the\n"
    "# next login, run sudo -H polaris --setup-host to turn this on, or --disable-kms to drop it.\n";

  inline bool write_text(const std::filesystem::path &path, std::string_view text) {
    std::ofstream out {path, std::ios::trunc | std::ios::binary};
    if (!out) {
      return false;
    }
    out << text;
    out.close();
    return static_cast<bool>(out);
  }

  enum class helper_e {
    ready,  ///< installed, and carrying cap_sys_admin
    missing,  ///< the polaris-kms package is not installed
    no_capability,  ///< installed, but the capability did not arrive
  };

  inline helper_e helper_state(const host_t &host) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(host.helper, ec)) || ec) {
      return helper_e::missing;
    }
    // The package applies the capability; this only checks it arrived. A filesystem mounted nosuid
    // drops file capabilities silently, and so does a deb whose postinst could not create the group.
    return host.holds_capability(host.helper) ? helper_e::ready : helper_e::no_capability;
  }

  inline std::string helper_refusal(helper_e state, const host_t &host) {
    const auto helper = host.helper.string();
    if (state == helper_e::missing) {
      return "DRM/KMS capture needs the polaris-kms package, which provides\n"
             "  " +
             helper +
             "\n"
             "It is separate because it is a second copy of the binary, and most hosts never capture\n"
             "this way. Install it with one of:\n"
             "  sudo dnf install polaris-kms\n"
             "  sudo rpm-ostree install polaris-kms\n"
             "  sudo pacman -S polaris-kms\n"
             "  sudo apt install polaris-kms\n"
             "then run this command again.\n";
    }
    return helper + " is installed but carries no cap_sys_admin, so it cannot capture\n"
                    "through DRM/KMS. That happens when its filesystem is mounted nosuid, or when the package's\n"
                    "install step could not finish. Reinstalling polaris-kms is the first thing to try.\n";
  }

  /**
   * @brief Remove drop-ins from the top of the service's ExecStart for as long as each one is doomed.
   *
   * systemd runs the ExecStart of the last drop-in that sets one, so taking that drop-in away hands
   * the service to the one beneath it, which can be just as unable to start: the old recipe's
   * 10-bazzite-kms.conf still names the copy an earlier host setup removed. So this carries on down
   * until the service would run something that is not doomed, or nothing but the unit's own command.
   *
   * @param doomed Whether an effective override has to go.
   * @param ec Why removal stopped early, when it did.
   * @return What each removed drop-in pointed the service at, top first.
   */
  template<class Doomed>
  std::vector<user_unit::exec_override_t> peel_drop_ins(const std::filesystem::path &dir, Doomed doomed, std::error_code &ec) {
    std::vector<user_unit::exec_override_t> removed;
    // Each pass removes a file, so the directory runs out long before this bound does.
    for (int pass = 0; pass < 256; ++pass) {
      auto top = user_unit::effective_exec_override(dir);
      if (!top.active() || !doomed(top)) {
        break;
      }
      if (!std::filesystem::remove(top.drop_in, ec) || ec) {
        if (!ec) {
          ec = std::make_error_code(std::errc::no_such_file_or_directory);
        }
        break;
      }
      removed.push_back(std::move(top));
    }
    return removed;
  }

  /// What the service runs once it is reloaded, as the end of a sentence.
  inline std::string service_runs(const std::filesystem::path &dir, const host_t &host) {
    const auto now = user_unit::effective_exec_override(dir);
    if (!now.active()) {
      return "the packaged binary again";
    }
    const auto named = (now.binary.empty() ? now.exec_start : now.binary.string()) + ", which " + now.drop_in.string() + " names";
    if (now.binary == host.runtime_copy) {
      return named + ": the old recipe's copy, with its own capability";
    }
    if (now.binary_missing) {
      return named + " and which is not an executable file,\n"
                     "so it still cannot start until that drop-in is fixed or removed";
    }
    return named;
  }

  inline std::string reload_steps(const account_t &account) {
    return "Reload and restart it now, as " + account.name + ":\n"
           "  systemctl --user daemon-reload\n"
           "  systemctl --user restart polaris\n";
  }

  /**
   * @brief Point the service at the helper, and take away a parked drop-in that did the same.
   *
   * A drop-in that already points the service at the helper stays exactly as it is. Writing it
   * again changes nothing systemd reads and still makes systemd ask for a daemon-reload. When the
   * service already runs the helper too, there is nothing to reload or restart, and saying there is
   * sends someone to restart a host that works.
   */
  inline bool turn_on(const account_t &account, const host_t &host, outcome_t &out) {
    namespace fs = std::filesystem;
    const auto helper = host.helper.string();
    const auto dir = drop_in_dir(account);
    const auto active = dir / std::string {user_unit::kms_drop_in_name};
    const auto parked = dir / std::string {user_unit::kms_parked_drop_in_name};

    const auto before = user_unit::effective_exec_override(dir);
    const bool already_pointed = before.active() && before.drop_in == active && before.binary == host.helper;
    if (!already_pointed) {
      if (!write_text(active, std::string {active_header} + drop_in_body(host.helper))) {
        out.result = result_e::failed;
        out.refusal = "Could not write [" + active.string() + "]\n";
        return false;
      }
      host.hand_to(active, account);
    }
    std::error_code ec;
    const bool had_parked = fs::exists(fs::symlink_status(parked, ec));
    if (had_parked) {
      fs::remove(parked, ec);
    }
    if (!already_pointed) {
      out.summary += "Pointed the polaris user service at " + helper + " (" + active.string() + ").\n";
      if (had_parked) {
        out.summary += "That replaces the drop-in an earlier run parked until " + account.name + " logged in again.\n";
      }
      out.summary += "The service still runs the old command until it is reloaded. As " + account.name + ":\n"
                     "  systemctl --user daemon-reload\n"
                     "  systemctl --user restart polaris\n";
    } else {
      if (had_parked) {
        out.summary += "Removed " + parked.string() + ", a parked copy of a drop-in that is on already.\n";
      }
      const auto running = host.service_running ? host.service_running(account, host.helper) : service_run_e::other;
      if (running == service_run_e::runs) {
        out.summary += "The polaris user service already runs " + helper + " (" + active.string() + "),\n"
                       "so nothing needs reloading or restarting.\n";
      } else if (running == service_run_e::runs_replaced) {
        out.summary += "The polaris user service is pointed at " + helper + " (" + active.string() + "),\n"
                       "but runs an older copy of it, which an update replaced. " +
                       reload_steps(account);
      } else {
        out.summary += "The polaris user service is already pointed at " + helper + " (" + active.string() + "),\n"
                       "but it is not running it now. " +
                       reload_steps(account);
      }
    }
    out.summary += capture_line(host.configured_capture ? host.configured_capture(account) : std::nullopt);
    out.result = result_e::on;
    return true;
  }

  /// How the account stands with the group in the account database, which is what its next login gets.
  enum class membership_e {
    joined_now,  ///< this run added it
    member,  ///< it was a member already
    not_member,  ///< it is not one, and only --enable-kms makes it one
  };

  /**
   * @brief Leave the drop-in under a name systemd ignores, and say what turns it on.
   *
   * An active drop-in already there points the service at a helper its session cannot execute, so
   * that service cannot start; it goes, and so does anything beneath it that could not start either.
   *
   * @param finish_command The command that turns the drop-in on after the login, as the summary prints it.
   */
  inline bool park(const account_t &account, const host_t &host, session_group_e state, membership_e membership, std::string_view finish_command, outcome_t &out) {
    namespace fs = std::filesystem;
    const std::string group {user_unit::kms_group};
    const auto dir = drop_in_dir(account);
    const auto active = dir / std::string {user_unit::kms_drop_in_name};
    const auto parked = dir / std::string {user_unit::kms_parked_drop_in_name};

    if (!write_text(parked, std::string {parked_header} + drop_in_body(host.helper))) {
      out.result = result_e::failed;
      out.refusal = "Could not write [" + parked.string() + "]\n";
      return false;
    }
    host.hand_to(parked, account);

    std::error_code ec;
    std::vector<user_unit::exec_override_t> removed;
    bool stuck = false;  // a drop-in beneath could not be removed, so the service still cannot start
    if (fs::exists(fs::symlink_status(active, ec))) {
      if (!fs::remove(active, ec) || ec) {
        out.result = result_e::failed;
        out.refusal = "Could not remove [" + active.string() + "], which points the polaris user service at a helper its\n"
                      "session cannot execute yet, so the service cannot start: " +
                      ec.message() + "\n";
        return false;
      }
      user_unit::exec_override_t gone;
      gone.drop_in = active;
      gone.binary = host.helper;
      removed.push_back(gone);
      // What was beneath it runs the service now. The helper is no more executable through another
      // drop-in, and a drop-in naming the copy an earlier host setup removed cannot start at all.
      const auto beneath = peel_drop_ins(
        dir,
        [&](const user_unit::exec_override_t &top) {
          std::error_code copy_ec;
          const bool copy_gone = !fs::is_regular_file(fs::symlink_status(host.runtime_copy, copy_ec));
          return top.binary == host.helper || (top.binary == host.runtime_copy && copy_gone);
        },
        ec
      );
      removed.insert(removed.end(), beneath.begin(), beneath.end());
      if (ec) {
        stuck = true;
        out.result = result_e::failed;
        out.refusal = "Could not remove a drop-in in [" + dir.string() + "] that still points the service at\n"
                      "a binary it cannot start: " +
                      ec.message() + "\n";
      }
    }

    // The service gets its groups from the account's service manager, which starts with the first
    // session and ends with the last one. Lingering keeps it from boot to shutdown, so there only a
    // reboot brings the group in, and saying "log out" would send someone round in a circle.
    const bool lingering = host.lingering && host.lingering(account);
    std::string how_to_finish = "log out and back in";
    if (membership == membership_e::not_member) {
      out.summary += account.name + " is not in the " + group + " group, so the service cannot execute the helper, and no\n"
                                                                "login changes that. So DRM/KMS capture is set up but not on.\n";
    } else if (state == session_group_e::no_manager) {
      how_to_finish = "log in as " + account.name;
      out.summary += "No session is running for " + account.name + ", so host setup cannot confirm that the " + group + " group\n"
                     "reaches the polaris user service, and pointing the service at a helper it cannot execute would\n"
                     "stop Polaris from starting at all. So DRM/KMS capture is set up but not on yet.\n";
    } else {
      out.summary += account.name + (membership == membership_e::member ? " is in the " + group + " group, but its session started before that" :
                                                                          " joined the " + group + " group just now") +
                     ",\n"
                     "and a session only picks up its groups when it starts. Pointing the polaris user service at the\n"
                     "helper now would stop Polaris from starting at all, so DRM/KMS capture is set up but not on yet.\n";
      if (lingering) {
        how_to_finish = "reboot";
        out.summary += "Lingering (loginctl enable-linger, which headless boot turns on) keeps the service manager\n"
                       "for " +
                       account.name + " running from boot to shutdown, so logging out and back in does not restart it; a reboot does.\n";
      } else if (membership == membership_e::member) {
        out.summary += "If you already logged out and back in since joining the group, another session of " + account.name + "\n"
                       "stayed open through it (an SSH login counts), so its service manager kept running. End every\n"
                       "session of " +
                       account.name + ", or reboot.\n";
      }
    }
    for (const auto &gone : removed) {
      if (gone.drop_in == active) {
        out.summary += "Removed " + active.string() + ", which pointed the service at the helper\n"
                       "before its session could execute it.\n";
      } else {
        out.summary += "Removed " + gone.drop_in.string() + ", which pointed the service at " + gone.binary.string() +
                       (gone.binary == host.helper ? " as well.\n" : ",\na copy that is no longer there.\n");
      }
    }
    if (!removed.empty()) {
      out.summary += "Once reloaded, the service runs " + service_runs(dir, host) + ".\n" + reload_steps(account);
    }
    if (stuck) {
      return false;
    }
    out.summary += "The drop-in waits at " + parked.string() + ", where systemd ignores it" +
                   (removed.empty() ? ",\nand capture carries on the way it does now." : ".");
    if (membership == membership_e::not_member) {
      out.summary += " To finish, run\n"
                     "  sudo -H polaris --setup-host --enable-kms\n"
                     "which adds " +
                     account.name + " to the group and says what comes next, or drop the parked drop-in with\n"
                                    "  sudo -H polaris --setup-host --disable-kms\n";
    } else {
      out.summary += " To finish, " + how_to_finish + ", then run\n"
                                                      "  " +
                     std::string {finish_command} +
                     "\n"
                     "again. It turns the drop-in on and is safe to run more than once" +
                     (finish_command == "sudo -H polaris --setup-host" ? std::string {".\n"} :
                                                                         std::string {";\nsudo -H polaris --setup-host on its own finishes it too.\n"});
    }
    out.result = result_e::parked;
    return true;
  }

  /// What rpm-ostree prints for every change it refuses while the group has a line in /etc/group.
  inline constexpr std::string_view rpm_ostree_group_error = "Could not find group 'polaris-kms' in group file";

  /// Why a polaris-kms line in /etc/group has to go, with the error people search for.
  inline std::string group_line_reason(const host_t &host) {
    return host.group_file.string() + " has a line for the " + std::string {user_unit::kms_group} + " group, which on this rpm-ostree host belongs in\n" +
           host.image_group_file.string() + " alone. While that line is there, rpm-ostree refuses every change, system updates\n"
                                            "included, with \"" +
           std::string {rpm_ostree_group_error} + "\".\n";
  }

  /**
   * @brief Write the file that gives an account the group through systemd's userdb, as nss-systemd(8) describes it.
   *
   * "username:groupname.membership", whose mere existence makes the membership. Its contents are not
   * read; the page recommends an empty JSON object, which is what userdbctl writes, as root, mode
   * 0644. A file that is there already is left exactly as it is. The directory is made 0755 only
   * when it is missing, as userdbctl makes it; Fedora's systemd package ships it 0700, and
   * systemd-userdbd reads it as root either way.
   *
   * @param written Set when this call created the file.
   */
  inline bool write_membership(const host_t &host, std::string_view account, bool &written, std::string &error) {
    namespace fs = std::filesystem;
    written = false;
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(host.userdb_dir, ec))) {
      if (!fs::create_directories(host.userdb_dir, ec) || ec) {
        error = "could not create " + host.userdb_dir.string() + ": " + ec.message();
        return false;
      }
      fs::permissions(host.userdb_dir, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec, fs::perm_options::replace, ec);
      if (ec || !host.own_by_root || !host.own_by_root(host.userdb_dir)) {
        error = "could not give " + host.userdb_dir.string() + " to root with mode 0755";
        return false;
      }
    }
    const auto file = membership_file(host, account);
    if (fs::exists(fs::symlink_status(file, ec))) {
      return true;
    }
    if (!write_text(file, "{}\n")) {
      error = "could not write " + file.string();
      return false;
    }
    written = true;
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read, fs::perm_options::replace, ec);
    if (ec || !host.own_by_root || !host.own_by_root(file)) {
      error = "could not give " + file.string() + " to root with mode 0644";
      return false;
    }
    return true;
  }

  /// The copies of /etc/group (and /etc/gshadow, where there is one) a repair keeps, under one suffix nothing holds yet.
  struct group_backups_t {
    std::filesystem::path group;
    std::filesystem::path gshadow;  ///< empty when the host has no /etc/gshadow

    bool empty() const {
      return group.empty();
    }
  };

  inline group_backups_t group_backup_paths(const host_t &host) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool has_gshadow = fs::exists(fs::symlink_status(host.gshadow_file, ec));
    for (int n = 0; n < 1000; ++n) {
      const auto suffix = std::string {".before-polaris"} + (n == 0 ? std::string {} : "." + std::to_string(n));
      group_backups_t paths {host.group_file.string() + suffix, has_gshadow ? fs::path {host.gshadow_file.string() + suffix} : fs::path {}};
      if (!fs::exists(fs::symlink_status(paths.group, ec)) && (paths.gshadow.empty() || !fs::exists(fs::symlink_status(paths.gshadow, ec)))) {
        return paths;
      }
    }
    return {};
  }

  /// The accounts the /etc/group lines name, in order, each once.
  inline std::vector<std::string> line_members(const image_group_t &image) {
    std::vector<std::string> names;
    for (const auto &etc_line : image.etc_lines) {
      for (const auto &name : group_line_members(etc_line)) {
        if (std::find(names.begin(), names.end(), name) == names.end()) {
          names.push_back(name);
        }
      }
    }
    return names;
  }

  /**
   * @brief Why a name on the line is not a member to keep, or nothing when it is one.
   *
   * root owns the helper and needs no membership, and nss-systemd never extends root's or nobody's
   * groups ("Don't allow extending these two special users", _nss_systemd_initgroups_dyn), so a
   * file for them would never count. A name with no account is given nothing at login either.
   */
  inline std::optional<std::string> not_a_member_to_keep(const host_t &host, const std::string &name) {
    if (name == "root") {
      return "root owns the helper and needs no membership";
    }
    if (name == "nobody") {
      return "systemd never gives nobody groups";
    }
    if (host.account_exists && !host.account_exists(name)) {
      return "there is no such account";
    }
    return std::nullopt;
  }

  /// "a, b and c"
  inline std::string name_list(const std::vector<std::string> &names) {
    std::string text;
    for (std::size_t i = 0; i < names.size(); ++i) {
      text += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    }
    return text;
  }

  /**
   * @brief What a run that leaves a /etc/group line in place says about it; nothing when there is none.
   *
   * Only --enable-kms takes the line out, because it changes how every account the line names holds
   * the group, and a plain run never changes anyone's groups. So a plain run, and --disable-kms,
   * which undoes only what --enable-kms does, say what the line breaks and what removes it.
   *
   * @param disabling The run is --disable-kms: it names the lines that take the line out without turning capture on.
   * @param account The account --disable-kms runs for, which is meant to lose the group; every other one on the line is named.
   */
  inline std::string group_line_notice(const host_t &host, bool disabling, std::string_view account) {
    const auto image = image_group_state(host);
    if (!image.blocks_rpm_ostree()) {
      return {};
    }
    const std::string group {user_unit::kms_group};
    const auto group_file = host.group_file.string();
    const auto text = group_line_reason(host);
    if (!disabling) {
      return text + "Take it out with\n"
                    "  sudo -H polaris --setup-host --enable-kms\n"
                    "which keeps a copy of " +
             group_file + " and gives every account the line names the group through systemd's\n"
                          "userdb instead.\n";
    }
    std::vector<std::string> others;
    for (const auto &name : line_members(image)) {
      if (name != account && !not_a_member_to_keep(host, name)) {
        others.push_back(name);
      }
    }
    std::string steps = text + "--disable-kms leaves " + group_file + " alone.";
    if (!others.empty()) {
      steps += " Taking the line out also takes the group from " + name_list(others) + ". To keep it\n"
               "for " +
               std::string {others.size() == 1 ? "that account" : "those accounts"} + ", give " + (others.size() == 1 ? "it" : "each") +
               " a membership file first";
      std::vector<std::string> cannot;
      for (const auto &name : others) {
        if (!membership_name_ok(name)) {
          cannot.push_back(name);
        }
      }
      steps += cannot.empty() ? ":\n" : " (" + name_list(cannot) + " cannot have one):\n";
      for (const auto &name : others) {
        if (membership_name_ok(name)) {
          steps += "  sudo install -m 0644 -o root -g root /dev/null \"" + membership_file(host, name).string() + "\"\n";
        }
      }
      steps += "Then take";
    } else {
      steps += " Take";
    }
    // A name no copy holds yet, so an earlier --enable-kms's copy is never overwritten.
    const auto backup = group_backup_paths(host).group;
    return steps + " the line out, keeping a copy:\n"
                   "  sudo cp -a " +
           group_file + " " + backup.string() + "\n"
                                                "  sudo groupdel " +
           group + "\n";
  }

  /**
   * @brief Give the account the group on an rpm-ostree host through systemd's userdb, and take out a /etc/group line that stops rpm-ostree.
   *
   * A line in /etc/group is how usermod joins a group, and on such a host it is the one thing that
   * must not happen: see image_group_t. So the account joins with a membership file instead, and a
   * line already there (copied by Polaris 1.5.0, or by hand as Bazzite's group page says) goes.
   *
   * It never leaves the host worse than it found it. Every refusal that can be decided is decided
   * before anything changes: NSS that would not ask systemd at login, and a name on the line that
   * cannot be a membership file's. Then /etc/group (and /etc/gshadow) are copied, every account the
   * line names gets its file, groupdel takes the line out, and membership is asked again the way
   * login asks it. If login still does not give the group, the copies go back exactly as they were
   * read, so the accounts keep the group and capture keeps working; the files stay, harmless.
   *
   * @param plain_run A plain --setup-host, which changes nobody's groups: it writes no file and runs
   *                  no groupdel, says what --enable-kms would do, and leaves membership as it finds it.
   * @return false when it refused or broke off; refusal says why, and summary what it had done.
   */
  inline bool join_through_userdb(const account_t &account, const host_t &host, const image_group_t &image, std::string_view finish_command, bool plain_run, membership_e &membership, outcome_t &out) {
    namespace fs = std::filesystem;
    const std::string group {user_unit::kms_group};
    const auto group_file = host.group_file.string();
    const bool line = !image.etc_lines.empty();
    const bool member_before = host.in_group(account);
    membership = member_before ? membership_e::member : membership_e::joined_now;
    if (plain_run) {
      if (line) {
        out.summary += group_line_notice(host, false, account.name);
      }
      if (!member_before) {
        membership = membership_e::not_member;
      }
      return true;
    }
    if (!line && member_before) {
      return true;
    }
    const auto nothing_changed = line ? group_file + " and DRM/KMS capture were left as they were.\n" : std::string {"DRM/KMS capture was left as it was.\n"};
    const auto why_line = line ? group_line_reason(host) : std::string {};

    // Every refusal that can be decided comes before the first change.
    if (const auto problem = userdb_nss_problem(host.nsswitch ? host.nsswitch() : std::nullopt); !problem.empty()) {
      out.refusal = why_line + "On this rpm-ostree host an account joins the " + group + " group through systemd's userdb, with a\n"
                               "membership file in " +
                    host.userdb_dir.string() + ", and never through " + group_file + ", where the group stops rpm-ostree from\n"
                                                                                     "applying any change. But login would not read that file here. " +
                    problem + "\n"
                              "Change /etc/nsswitch.conf so login asks systemd and finds the group, for example with\n"
                              "  group:      files altfiles systemd\n"
                              "and no initgroups line, then run " +
                    std::string {finish_command} + " again. " + nothing_changed;
      return false;
    }
    // Members to keep, and names on the line that are not: they lose nothing when the line goes.
    std::vector<std::string> named;
    std::vector<std::string> dropped;
    for (const auto &name : line_members(image)) {
      if (const auto why = not_a_member_to_keep(host, name)) {
        dropped.push_back(name + " (" + *why + ")");
      } else {
        named.push_back(name);
      }
    }
    std::vector<std::string> unusable;
    std::copy_if(named.begin(), named.end(), std::back_inserter(unusable), [](const std::string &name) {
      return !membership_name_ok(name);
    });
    if (!unusable.empty()) {
      out.refusal = why_line + "The line names " + name_list(unusable) + ", which cannot be the name of a membership file in\n" +
                    host.userdb_dir.string() + ", so taking the line out would take the group from " + (unusable.size() == 1 ? "it" : "them") +
                    ". Take " + (unusable.size() == 1 ? "that name" : "those names") + " off the line by\n"
                                                                                      "hand, or give the group another way, then run " +
                    std::string {finish_command} + " again. " + nothing_changed;
      return false;
    }
    // groupdel refuses a group named on two lines, and one that is some account's primary group.
    if (image.etc_lines.size() > 1) {
      out.refusal = why_line + group_file + " has " + std::to_string(image.etc_lines.size()) + " lines for the " + group +
                    " group, and groupdel refuses a group named more than\n"
                    "once. Take the extra lines out by hand (sudo grpck lists them), then run " +
                    std::string {finish_command} + " again. " + nothing_changed;
      return false;
    }
    if (line && host.primary_group_of) {
      std::uint32_t gid = 0;
      const auto &only = image.etc_lines.front();
      const auto third = only.find(':', only.find(':') + 1);
      const auto fourth = third == std::string::npos ? std::string::npos : only.find(':', third + 1);
      const auto digits = fourth == std::string::npos ? std::string_view {} : std::string_view {only}.substr(third + 1, fourth - third - 1);
      const auto [last, err] = std::from_chars(digits.data(), digits.data() + digits.size(), gid);
      if (err == std::errc() && last == digits.data() + digits.size() && !digits.empty()) {
        if (const auto holder = host.primary_group_of(gid)) {
          out.refusal = why_line + "It is the primary group of " + *holder + ", and groupdel refuses to remove an account's primary\n"
                                   "group. Give " +
                        *holder + " another primary group, then run " + std::string {finish_command} + " again. " + nothing_changed;
          return false;
        }
      }
    }
    std::vector<std::string> keep = named;
    if (!member_before && std::find(keep.begin(), keep.end(), account.name) == keep.end()) {
      if (!membership_name_ok(account.name)) {
        out.refusal = "Cannot name a userdb membership file after the account [" + account.name + "]. " + nothing_changed;
        return false;
      }
      keep.push_back(account.name);
    }

    group_backups_t backup;
    if (line) {
      backup = group_backup_paths(host);
      bool copied = !backup.empty() && host.run("keep a copy of " + group_file, std::format(R"(cp -a "{}" "{}")", group_file, backup.group.string()));
      if (copied && !backup.gshadow.empty()) {
        copied = host.run("keep a copy of " + host.gshadow_file.string(), std::format(R"(cp -a "{}" "{}")", host.gshadow_file.string(), backup.gshadow.string()));
      }
      if (!copied) {
        out.refusal = why_line + "Could not keep a copy of " + group_file + (backup.gshadow.empty() ? "" : " and " + host.gshadow_file.string()) +
                      " before taking that line out, so " + nothing_changed;
        return false;
      }
    }
    const auto copies = line ? backup.group.string() + (backup.gshadow.empty() ? std::string {} : " and " + backup.gshadow.string()) : std::string {};

    // The files first, so nobody the line names is without the group once it goes.
    std::vector<std::string> wrote;
    for (const auto &name : keep) {
      bool written = false;
      std::string error;
      if (!write_membership(host, name, written, error)) {
        out.refusal = "Could not give " + name + " the " + group + " group through systemd's userdb: " + error + ".\n" +
                      (wrote.empty() ? std::string {} : "The membership files written before that stay; they are harmless.\n") +
                      (line ? why_line + "That line is still there, and the copy is at " + copies + ".\n" : std::string {"DRM/KMS capture was left as it was.\n"});
        return false;
      }
      if (written) {
        wrote.push_back(name);
      }
    }
    const auto gave = [&](const std::string &name) {
      return membership_file(host, name).string() + (std::find(wrote.begin(), wrote.end(), name) == wrote.end() ? ", which was there already" : std::string {});
    };

    bool groupdel_ok = true;
    if (line) {
      // groupdel takes the group's entry out of /etc/group, and out of /etc/gshadow where it has one,
      // and never touches /usr/lib/group, so the group itself stays as the package defines it.
      groupdel_ok = host.run("take the " + group + " line out of " + group_file, std::format(R"(groupdel "{}")", group));
      // groupdel can fail after it rewrote /etc/group, as when only /etc/gshadow could not be updated,
      // so what counts is whether the line is still there.
      const auto now = groupdel_ok ? std::optional<std::string> {} : read_small_file(host.group_file);
      if (!groupdel_ok && (!now || !group_file_lines(*now, group).empty())) {
        out.refusal = why_line + "Could not take it out: groupdel failed, and the line above gives its exit status. 8 means the\n"
                                 "group is some account's primary group, and 10 that groupdel could not update " +
                      group_file + ", as when\n"
                                   "the group has two lines there. The copy is at " +
                      copies + ", and the membership files stay; they\n"
                               "are harmless. Fix that and run\n  " +
                      std::string {finish_command} + "\nagain.\n";
        return false;
      }
    }

    // What login will do, asked the way login asks it, for every account that should hold the group now.
    std::vector<std::string> lacking;
    for (const auto &name : keep) {
      account_t each = account;
      each.name = name;
      if (!host.in_group(each)) {
        lacking.push_back(name);
      }
    }
    if (!lacking.empty()) {
      if (line) {
        // Put the copies back as they were read: rename over the original, so no reader ever sees half a file.
        bool restored = true;
        for (const auto &[original, copy] : {std::pair {host.group_file, backup.group}, std::pair {host.gshadow_file, backup.gshadow}}) {
          if (copy.empty()) {
            continue;
          }
          const auto staged = original.string() + ".polaris-restore";
          restored = restored && host.run("put back " + original.string(), std::format(R"(cp -a "{}" "{}")", copy.string(), staged)) &&
                     host.run("put back " + original.string(), std::format(R"(mv -f "{}" "{}")", staged, original.string()));
        }
        if (restored) {
          out.refusal = "Took the " + group + " line out of " + group_file + ", but login then did not give " + name_list(lacking) + " the group through\n"
                        "systemd's userdb, although the membership files are in place. So " +
                        group_file + " is back exactly as it was,\n"
                                     "copied back from " +
                        copies + ": every account the line names keeps the group and DRM/KMS capture\n"
                                 "keeps working, and rpm-ostree still refuses every change while the line is there. The membership\n"
                                 "files stay in " +
                        host.userdb_dir.string() + "; they are harmless. Nothing else was changed.\n";
        } else {
          out.refusal = "Took the " + group + " line out of " + group_file + ", but login then did not give " + name_list(lacking) + " the group through\n"
                        "systemd's userdb, and putting " +
                        group_file + " back failed. Put it back by hand, so the accounts on the line keep\n"
                                     "the group:\n"
                                     "  sudo cp -a " +
                        backup.group.string() + " " + group_file + "\n" +
                        (backup.gshadow.empty() ? std::string {} : "  sudo cp -a " + backup.gshadow.string() + " " + host.gshadow_file.string() + "\n");
        }
        return false;
      }
      std::error_code ec;
      for (const auto &name : wrote) {
        fs::remove(membership_file(host, name), ec);
      }
      out.refusal = "Wrote the membership file, but login still does not give " + name_list(lacking) + " the " + group + " group, so systemd here\n"
                    "does not read membership files from " +
                    host.userdb_dir.string() + " (that takes systemd 249 or later). Removed what this run\n"
                                               "wrote there again. On an rpm-ostree host Polaris does not fall back to " +
                    group_file + ", where the group\n"
                                 "stops rpm-ostree from applying any change. DRM/KMS capture was left as it was.\n";
      return false;
    }

    if (line) {
      out.summary += why_line + "Took that line out with groupdel, and kept a copy at " + copies + ".\n";
      if (!groupdel_ok) {
        out.summary += "groupdel reported an error, but the line is gone from " + group_file + "; its exit status is in the log above.\n";
      }
      for (const auto &name : keep) {
        if (name != account.name || member_before) {
          out.summary += name + " keeps the group through systemd's userdb instead: " + gave(name) + ".\n";
        }
      }
      if (!dropped.empty()) {
        out.summary += "Left out, with no membership file: " + name_list(dropped) + ".\n";
      }
    }
    if (!member_before) {
      out.summary += "Gave " + account.name + " the " + group + " group with " + gave(account.name) + ",\n"
                     "which systemd reads at login. On this rpm-ostree host the group stays out of " +
                     group_file + ", where it would\n"
                                  "stop rpm-ostree from applying any change, system updates included.\n";
    }
    return true;
  }

  /**
   * @brief Point the polaris user service at the packaged helper, or park that until the next login.
   *
   * Safe to run again: with the group live it turns a parked drop-in on, and without it a second
   * run leaves the same one parked drop-in. A drop-in an earlier release wrote active while the group
   * was not live is exactly the service that cannot start, so parking takes that one away.
   *
   * @param finish_command The command that finishes the job after a login, as the summary prints it.
   * @param plain_run A plain --setup-host (the move off the old recipe's copy), which on an rpm-ostree
   *                  host writes no membership file and runs no groupdel; see join_through_userdb.
   */
  inline outcome_t enable(const account_t &account, const host_t &host, std::string_view finish_command, bool plain_run = false) {
    namespace fs = std::filesystem;
    outcome_t out;
    const std::string group {user_unit::kms_group};

    if (const auto helper = helper_state(host); helper != helper_e::ready) {
      out.refusal = helper_refusal(helper, host);
      return out;
    }

    auto membership = membership_e::member;
    if (const auto image = image_group_state(host); image.layered) {
      // On an rpm-ostree host such as Bazzite the group belongs to the layered polaris-kms package.
      // usermod would put it in /etc/group, and from then on rpm-ostree refuses every change.
      if (!join_through_userdb(account, host, image, finish_command, plain_run, membership, out)) {
        return out;
      }
    } else if (!host.in_group(account)) {
      // Only members may execute the helper, so a capability here is not a capability for every
      // local account, which is what marking /usr/bin/polaris used to mean.
      const auto join_command = std::format(R"(usermod -aG "{}" "{}")", group, account.name);
      if (!host.run("add " + account.name + " to the " + group + " group", join_command)) {
        out.refusal = "Could not add " + account.name + " to the " + group + " group, so DRM/KMS capture was left as it was.\n";
        return out;
      }
      out.summary += "Added " + account.name + " to the " + group + " group.\n";
      membership = membership_e::joined_now;
    }

    const auto dir = drop_in_dir(account);
    // Written as root into somebody else's home, so every directory made on the way has to end up
    // theirs, or their own later `systemctl --user edit` fails.
    std::error_code ec;
    std::vector<fs::path> created;
    for (auto d = dir; !d.empty() && d != account.home && !fs::exists(d, ec); d = d.parent_path()) {
      created.push_back(d);
    }
    fs::create_directories(dir, ec);
    if (ec) {
      out.refusal = "Could not create [" + dir.string() + "]: " + ec.message() + "\n";
      return out;
    }
    for (auto it = created.rbegin(); it != created.rend(); ++it) {
      host.hand_to(*it, account);
    }
    host.hand_to(dir, account);

    const auto state = host.session_group(account);
    // Only a plain run on an rpm-ostree host leaves an account outside the group, and park says what joins it.
    if (state == session_group_e::live && membership != membership_e::not_member) {
      turn_on(account, host, out);
    } else {
      park(account, host, state, membership, finish_command, out);
    }
    if (out.result == result_e::on || out.result == result_e::parked) {
      out.summary += kwin_virtual_display_note(host.configured_capture ? host.configured_capture(account) : std::nullopt);
    }
    return out;
  }

  /**
   * @brief Whether the service is pointed at the helper by a manager that cannot execute it.
   *
   * What 1.4.13 left behind: --enable-kms wrote 20-polaris-kms.conf straight away, so until the
   * account's service manager restarted with the group, the service failed with status=203/EXEC.
   * A manager that is not running yet starts with what the account database says, so there only a
   * missing membership means it will not be able to either.
   */
  inline bool helper_unreachable(const user_unit::exec_override_t &override, const account_t &account, const host_t &host) {
    if (!override.active() || override.binary != host.helper ||
        override.drop_in.filename() != std::filesystem::path {std::string {user_unit::kms_drop_in_name}}) {
      return false;
    }
    // An uninstalled helper is setup_host_advice's to explain, with its own two ways out.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(host.helper, ec)) || ec) {
      return false;
    }
    switch (host.session_group(account)) {
      case session_group_e::live:
        return false;
      case session_group_e::not_live:
        return true;
      case session_group_e::no_manager:
        return !host.in_group(account);
    }
    return false;
  }

  /**
   * @brief What a plain --setup-host does about DRM/KMS: finish a parked drop-in, or park one that stops the service.
   *
   * A plain run is the command every install's notes print, so it never adds an account to a group,
   * which is --enable-kms's decision to make, and never fails host setup over DRM/KMS: a drop-in it
   * cannot turn on yet stays parked, and the summary says why and what turns it on. A /etc/group line
   * that stops rpm-ostree is --enable-kms's to take out too, so a plain run says so and leaves it.
   */
  inline outcome_t settle(const account_t &account, const host_t &host) {
    namespace fs = std::filesystem;
    outcome_t out;
    out.result = result_e::unchanged;
    const auto dir = drop_in_dir(account);
    const auto parked = dir / std::string {user_unit::kms_parked_drop_in_name};

    std::error_code ec;
    const bool has_parked = fs::exists(fs::symlink_status(parked, ec));
    if (!has_parked && !helper_unreachable(user_unit::effective_exec_override(dir), account, host)) {
      out.summary = group_line_notice(host, false, account.name);
      return out;
    }

    const auto membership = host.in_group(account) ? membership_e::member : membership_e::not_member;
    const auto state = host.session_group(account);
    if (has_parked && membership == membership_e::member && state == session_group_e::live) {
      if (const auto helper = helper_state(host); helper != helper_e::ready) {
        out.result = result_e::parked;
        out.summary = "DRM/KMS capture for " + account.name + " waits at " + parked.string() + ", and its session holds the\n" +
                      std::string {user_unit::kms_group} + " group now, but " + host.helper.string() +
                      (helper == helper_e::missing ? " is not installed" : " carries no cap_sys_admin") +
                      ", so it stays parked. Install\n"
                      "polaris-kms and run sudo -H polaris --setup-host again to turn it on, or drop it with\n"
                      "  sudo -H polaris --setup-host --disable-kms\n";
        out.summary += group_line_notice(host, false, account.name);
        return out;
      }
      turn_on(account, host, out);
      out.summary += group_line_notice(host, false, account.name);
      return out;
    }
    park(account, host, state, membership, "sudo -H polaris --setup-host", out);
    out.summary += group_line_notice(host, false, account.name);
    return out;
  }

  /**
   * @brief Move a host that runs the Bazzite guide's copy onto the packaged helper.
   *
   * The copy carries its own capability and is what captures today. It goes, and so do the drop-in
   * that pointed at it and the capability on the packaged binary, only once the helper has replaced
   * it; while the helper has to wait for a login, the copy stays exactly as it is, refreshed if it
   * fell behind this build.
   *
   * @param exe The packaged binary running host setup, which a stale copy is refreshed from.
   * @param copy_stale The copy holds another build than @p exe.
   */
  inline outcome_t move_off_runtime_copy(const account_t &account, const host_t &host, const std::filesystem::path &exe, bool copy_stale) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto copy = host.runtime_copy.string();

    const auto refresh_copy = [&](outcome_t &out) {
      // install(1) unlinks the old copy first, so a service still running it keeps its image and the
      // write cannot fail with ETXTBSY.
      if (host.run("refresh the DRM/KMS runtime copy", std::format(R"(install -D -m 0755 "{}" "{}")", exe.string(), copy)) &&
          host.run("restore the runtime copy's DRM/KMS capability", std::format(R"(setcap cap_sys_admin+ep "{}")", copy))) {
        out.copy_refreshed = true;
        return true;
      }
      out.result = result_e::failed;
      out.refusal = "Could not refresh " + copy + " from " + exe.string() + ".\n";
      return false;
    };

    if (helper_state(host) != helper_e::ready) {
      // No helper to move to yet. A working host that cannot migrate today is not a host to break,
      // so a copy that fell behind is refreshed rather than left running an older Polaris.
      outcome_t out;
      out.result = result_e::unchanged;
      if (copy_stale && refresh_copy(out)) {
        out.summary = "Refreshed " + copy + ", the copy the polaris user service for [" + account.name + "] runs, from " + exe.string() + ".\n"
                      "It held another build, so that service was still running an older Polaris than the package. Restart it as " +
                      account.name +
                      ":\n"
                      "  systemctl --user restart polaris\n"
                      "Install the polaris-kms package and run this again to stop needing that: the capability\n"
                      "moves into a file the package manager owns, and updates stop taking it away.\n";
      }
      return out;
    }

    // The old recipe's drop-in, which has to go with the copy it names: left behind, it is what the
    // service falls back to, and execs a file that is gone, the moment 20-polaris-kms.conf is removed.
    const auto dir = drop_in_dir(account);
    const auto before = user_unit::effective_exec_override(dir);
    const auto copy_drop_in = before.active() && before.binary == host.runtime_copy ? before.drop_in : fs::path {};

    auto out = enable(account, host, "sudo -H polaris --setup-host", true);
    if (out.result == result_e::on) {
      out.summary = "Moved DRM/KMS capture off " + copy + ", the copy no package owned.\n" + out.summary;
      if (fs::remove(host.runtime_copy, ec) && !ec) {
        out.summary += "Removed " + copy + ".\n";
        if (!copy_drop_in.empty() && copy_drop_in.filename() != fs::path {std::string {user_unit::kms_drop_in_name}} &&
            fs::remove(copy_drop_in, ec) && !ec) {
          out.summary += "Removed " + copy_drop_in.string() + ", the old recipe's drop-in, which pointed the service at that copy.\n";
        }
      }
      if (host.holds_capability(exe)) {
        if (!host.run("remove the DRM/KMS capability from the packaged binary", std::format(R"(setcap -r "{}")", exe.string()))) {
          out.result = result_e::failed;
          out.refusal = "Could not remove cap_sys_admin from " + exe.string() + ".\n";
          return out;
        }
        out.summary += "Took cap_sys_admin off " + exe.string() + ", which the helper holds instead.\n";
      }
      out.summary += "Updates leave this alone from now on; there is nothing to re-run after one.\n";
      return out;
    }
    if (out.result == result_e::parked) {
      out.summary = "DRM/KMS capture is moving off " + copy + ", the copy no package owned, onto the packaged helper.\n" + out.summary +
                    "Until then the service keeps running " + copy + " with its own capability. The run\n"
                    "after the login removes that copy, and the capability on " +
                    exe.string() + ", once the helper has taken over.\n";
      if (copy_stale && refresh_copy(out)) {
        out.summary += "Refreshed " + copy + " from " + exe.string() + " meanwhile, because it held another build.\n"
                       "Restart the service to run this one, as " +
                       account.name + ":\n"
                                      "  systemctl --user restart polaris\n";
      }
    }
    return out;
  }

  /**
   * @brief Take DRM/KMS capture off this host, including the parts the Bazzite guide added by hand.
   *
   * The inverse of --enable-kms, and of the copy recipe, because a host that keeps any one piece
   * keeps the capability. The drop-ins go first, every one from the top that points the service at
   * the helper or the copy: a drop-in left beneath would take over, and one naming the copy removed
   * next would leave a service that cannot exec, which systemd reports as status=203/EXEC and nothing
   * else explains. The userdb membership file --enable-kms writes on an rpm-ostree host goes too, by
   * its exact name; a /etc/group line stays, and the summary says what it breaks and what removes it.
   *
   * @param account The account whose service to put back; null when there is none to name.
   * @param exe The packaged binary, whose own capability comes off too.
   */
  inline outcome_t disable(const account_t *account, const host_t &host, const std::filesystem::path &exe) {
    namespace fs = std::filesystem;
    outcome_t out;
    std::error_code ec;
    const auto copy = host.runtime_copy.string();
    const bool copy_exists = fs::is_regular_file(fs::symlink_status(host.runtime_copy, ec)) && !ec;

    fs::path dir;
    user_unit::exec_override_t service_override;
    fs::path parked;
    if (account) {
      dir = drop_in_dir(*account);
      service_override = user_unit::effective_exec_override(dir);
      if (const auto candidate = dir / std::string {user_unit::kms_parked_drop_in_name}; fs::exists(fs::symlink_status(candidate, ec))) {
        parked = candidate;
      }
    }

    fs::path membership;
    if (account && membership_name_ok(account->name)) {
      if (const auto candidate = membership_file(host, account->name); fs::exists(fs::symlink_status(candidate, ec))) {
        membership = candidate;
      }
    }

    const auto plan = user_unit::kms_teardown_plan(service_override, host.holds_capability(exe), copy_exists, host.runtime_copy, parked, host.helper);
    if (plan.empty() && membership.empty()) {
      out.result = result_e::unchanged;
      out.summary = "DRM/KMS capture was not enabled here: no capability on " + exe.string() + ", no " + copy +
                    ", and no service drop-in pointing at one. Nothing to remove.\n" + group_line_notice(host, true, account ? account->name : std::string {});
      return out;
    }

    std::vector<user_unit::exec_override_t> removed;
    if (!plan.drop_in.empty()) {
      removed = peel_drop_ins(
        dir,
        [&](const user_unit::exec_override_t &top) {
          return top.binary == host.helper || top.binary == host.runtime_copy;
        },
        ec
      );
      for (const auto &gone : removed) {
        out.summary += "Removed " + gone.drop_in.string() + ", which pointed the service at " + gone.binary.string() + ".\n";
      }
      if (ec) {
        out.refusal = "Could not remove a DRM/KMS service drop-in in [" + dir.string() + "]: " + ec.message() + "\n";
        return out;
      }
      out.summary += "Once reloaded, the service runs " + service_runs(dir, host) + ".\n";
    }
    if (!plan.parked_drop_in.empty()) {
      if (!fs::remove(plan.parked_drop_in, ec) || ec) {
        out.refusal = "Could not remove the parked DRM/KMS service drop-in [" + plan.parked_drop_in.string() + "]: " + ec.message() + "\n";
        return out;
      }
      out.summary += "Removed " + plan.parked_drop_in.string() + ", which --enable-kms parked until the next login.\n";
    }
    if (!membership.empty()) {
      if (!fs::remove(membership, ec) || ec) {
        out.refusal = "Could not remove the userdb membership file [" + membership.string() + "]: " + ec.message() + "\n";
        return out;
      }
      out.summary += "Removed " + membership.string() + ", the membership file that gave " + account->name + " the\n" +
                     std::string {user_unit::kms_group} + " group through systemd's userdb.\n";
    }
    // Only after the drop-ins: a service still pointed at a copy that is gone cannot start at all,
    // which is worse than one still holding a capability it does not need.
    if (plan.remove_guide_copy) {
      if (!fs::remove(host.runtime_copy, ec) || ec) {
        out.refusal = "Could not remove the DRM/KMS runtime copy [" + copy + "]: " + ec.message() + "\n";
        return out;
      }
      out.summary += "Removed " + copy + ", the copy that carried its own capability.\n";
    }
    if (plan.clear_binary_capability) {
      if (!host.run("remove the DRM/KMS capability", std::format(R"(setcap -r "{}")", exe.string()))) {
        out.refusal = "Could not remove cap_sys_admin from " + exe.string() + ".\n";
        return out;
      }
      out.summary += "Removed cap_sys_admin from " + exe.string() + ".\n";
    }

    if (!removed.empty()) {
      out.summary += "The service still runs the old command until it is reloaded. As " + account->name + ":\n"
                     "  systemctl --user daemon-reload\n"
                     "  systemctl --user restart polaris\n";
    }
    out.summary += "DRM/KMS capture is off. Polaris keeps capturing through its other paths; --enable-kms puts it back.\n";
    out.summary += group_line_notice(host, true, account ? account->name : std::string {});
    out.result = result_e::off;
    return out;
  }

  /// What host setup finds about DRM/KMS before it changes anything.
  struct setup_facts_t {
    bool enable_kms = false;  ///< --enable-kms was asked for
    bool disable_kms = false;  ///< --disable-kms was asked for
    bool runtime_copy_in_use = false;  ///< the service runs the guide's copy, and the packaged binary is running setup
    bool parked = false;  ///< an earlier run parked the drop-in until the account logged in again
    bool helper_unreachable = false;  ///< the service is pointed at the helper by a manager that cannot execute it
    bool group_line = false;  ///< an rpm-ostree host's /etc/group has a polaris-kms line, which stops every rpm-ostree change
  };

  /// The one thing host setup does about DRM/KMS on a run.
  enum class setup_step_e {
    none,  ///< nothing: a plain run with nothing waiting, which may then say "nothing to do"
    enable,  ///< --enable-kms
    disable,  ///< --disable-kms
    move_off_copy,  ///< a plain run on the old recipe's copy
    settle,  ///< a plain run with a parked drop-in, one that stops the service, or a /etc/group line that stops rpm-ostree
  };

  /**
   * @brief Decide what a run does about DRM/KMS; "nothing to do" is only true when this says none.
   *
   * A plain run is the command the package notes print, so it is also the one that has to notice a
   * drop-in waiting for a login, one an earlier release wrote that stops the service, and a
   * /etc/group line that stops rpm-ostree from applying any change.
   */
  inline setup_step_e setup_step(const setup_facts_t &facts) {
    if (facts.enable_kms) {
      return setup_step_e::enable;
    }
    if (facts.disable_kms) {
      return setup_step_e::disable;
    }
    if (facts.runtime_copy_in_use) {
      return setup_step_e::move_off_copy;
    }
    if (facts.parked || facts.helper_unreachable || facts.group_line) {
      return setup_step_e::settle;
    }
    return setup_step_e::none;
  }

  /// Fill in what the account's drop-in directory and service manager say; nothing without an account.
  inline setup_facts_t read_facts(setup_facts_t facts, const account_t *account, const host_t &host) {
    if (!account) {
      return facts;
    }
    const auto dir = drop_in_dir(*account);
    std::error_code ec;
    facts.parked = std::filesystem::exists(std::filesystem::symlink_status(dir / std::string {user_unit::kms_parked_drop_in_name}, ec));
    facts.helper_unreachable = helper_unreachable(user_unit::effective_exec_override(dir), *account, host);
    facts.group_line = image_group_state(host).blocks_rpm_ostree();
    return facts;
  }

  /// What a run without root says about a drop-in that waits or stops the service, or a line that stops rpm-ostree, before it asks for root.
  inline std::string waiting_notice(const setup_facts_t &facts, const account_t &account, const host_t &host) {
    const auto dir = drop_in_dir(account);
    const std::string group {user_unit::kms_group};
    std::string text;
    if (facts.helper_unreachable) {
      text = "The polaris user service for [" + account.name + "] is pointed at " + host.helper.string() + " by\n" +
             (dir / std::string {user_unit::kms_drop_in_name}).string() + ", but the session it starts from does not hold the " + group +
             "\ngroup, so the service cannot start (systemd reports status=203/EXEC). Host setup parks that drop-in,\n"
             "so Polaris starts again, and says what turns DRM/KMS capture back on.\n";
    } else if (facts.parked) {
      text = "DRM/KMS capture for [" + account.name + "] is parked at " + (dir / std::string {user_unit::kms_parked_drop_in_name}).string() +
             "\nuntil that account logs in with the " + group + " group. Host setup turns it on once it has.\n";
    }
    if (facts.group_line) {
      text += group_line_notice(host, false, account.name);
    }
    return text;
  }
}  // namespace platf::kms_enable
