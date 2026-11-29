/**
 * @file tests/unit/platform/test_kms_enable.cpp
 * @brief Test that --setup-host turns DRM/KMS capture on only once the account's session can use it.
 */
#include "../../tests_common.h"

#ifdef __linux__

#include <src/platform/linux/kms_enable.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <grp.h>
#include <pwd.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace ke = platf::kms_enable;
namespace uu = platf::user_unit;

namespace {
  constexpr std::uint32_t streamer_uid = 1000;
  constexpr std::uint32_t kms_gid = 957;

  fs::path make_scratch() {
    auto pattern = (fs::temp_directory_path() / "polaris-kms-enable-XXXXXX").string();
    const char *made = mkdtemp(pattern.data());
    if (made == nullptr) {
      throw std::runtime_error("mkdtemp failed");
    }
    return made;
  }

  void write(const fs::path &path, const std::string &content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
  }

  std::string read(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  /**
   * Everything host setup would touch, under a scratch directory: the helper, the guide's copy, the
   * packaged binary and the account's home. Commands are recorded, never run, and the account
   * database and /proc answer what each test says they answer.
   */
  struct fake_host_t {
    fs::path root = make_scratch();
    ke::account_t account {"streamer", root / "home/streamer", streamer_uid, streamer_uid};
    std::set<fs::path> capabilities;
    bool member = true;  ///< what the account database says
    ke::session_group_e session = ke::session_group_e::live;  ///< what the running manager holds
    std::vector<std::string> commands;
    std::vector<fs::path> handed;
    bool lingering = false;
    std::vector<std::string> failing;  ///< commands starting with one of these fail
    ke::service_run_e service = ke::service_run_e::other;  ///< what the account's polaris user service runs now
    std::optional<std::string> capture;  ///< the capture the account's polaris.conf sets; nothing when unread
    bool rpm_ostree = false;  ///< an ostree host whose /usr/lib/group holds polaris-kms, the layered package's group
    bool userdb_in_nss = true;  ///< nsswitch.conf's group line names systemd
    /// nsswitch.conf while it names systemd; Bazzite's shape, without [SUCCESS=merge]
    std::string nsswitch_conf = "passwd:     files altfiles systemd\ngroup:      files altfiles systemd\n";
    bool userdb_reads_membership = true;  ///< systemd reads membership files (249 and later)
    std::vector<fs::path> rooted;  ///< what host setup handed to root
    std::optional<std::pair<std::uint32_t, std::string>> primary;  ///< an account whose primary group has this id
    std::set<std::string> no_account;  ///< names the account database does not know
    bool groupdel_fails_after_removing = false;  ///< groupdel rewrites /etc/group, then fails, as on a gshadow error

    fake_host_t() {
      fs::create_directories(account.home);
    }

    fake_host_t(const fake_host_t &) = delete;
    fake_host_t &operator=(const fake_host_t &) = delete;

    ~fake_host_t() {
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    fs::path helper() const {
      return root / "usr/libexec/polaris/polaris-kms";
    }

    fs::path copy() const {
      return root / "usr/local/bin/polaris-kms";
    }

    fs::path exe() const {
      return root / "usr/bin/polaris";
    }

    fs::path active() const {
      return ke::drop_in_dir(account) / "20-polaris-kms.conf";
    }

    fs::path parked() const {
      return ke::drop_in_dir(account) / "20-polaris-kms.conf.disabled-until-relogin";
    }

    /// The drop-in the old Bazzite recipe had people write by hand, pointing at its copy.
    fs::path recipe_drop_in() const {
      return ke::drop_in_dir(account) / "10-bazzite-kms.conf";
    }

    void write_recipe_drop_in() {
      write(recipe_drop_in(), "[Service]\nExecStart=\nExecStart=" + copy().string() + "\n");
    }

    /// What 1.4.13's --enable-kms wrote whether or not the group was live.
    void write_active_drop_in() {
      write(active(), "[Service]\nExecStart=\nExecStart=" + helper().string() + "\n");
    }

    void install_helper() {
      write(helper(), "helper");
      capabilities.insert(helper());
    }

    /// The Bazzite recipe: a copy with its own capability, and a packaged binary that may hold one too.
    void follow_the_old_recipe() {
      write(exe(), "packaged");
      write(copy(), "copy");
      capabilities.insert(copy());
      capabilities.insert(exe());
    }

    bool ran(const std::string &prefix) const {
      return std::any_of(commands.begin(), commands.end(), [&](const std::string &command) {
        return command.starts_with(prefix);
      });
    }

    fs::path etc_group() const {
      return root / "etc/group";
    }

    fs::path image_group() const {
      return root / "usr/lib/group";
    }

    fs::path gshadow() const {
      return root / "etc/gshadow";
    }

    fs::path userdb() const {
      return root / "etc/userdb";
    }

    fs::path membership(const std::string &name) const {
      return userdb() / (name + ":polaris-kms.membership");
    }

    /// Bazzite with polaris-kms layered: the package's group is in /usr/lib/group, /etc/group has what is given.
    void layer_on_rpm_ostree(const std::string &etc_group_text = "root:x:0:\nwheel:x:10:streamer\nstreamer:x:1000:\n") {
      rpm_ostree = true;
      member = false;
      write(image_group(), "root:x:0:\nwheel:x:10:\ninput:x:104:\npolaris-kms:x:959:\n");
      write(etc_group(), etc_group_text);
    }

    std::vector<std::string> kms_lines() const {
      return ke::group_file_lines(read(etc_group()), "polaris-kms");
    }

    /// What login would give an account: a line in the fake /etc/group, or a membership file systemd reads.
    bool login_gives(const std::string &name) const {
      for (const auto &line : kms_lines()) {
        const auto members = ke::group_line_members(line);
        if (std::find(members.begin(), members.end(), name) != members.end()) {
          return true;
        }
      }
      return userdb_in_nss && ke::userdb_nss_problem(nsswitch_conf).empty() && userdb_reads_membership && fs::exists(membership(name));
    }

    /// The double-quoted arguments of a recorded command.
    static std::vector<std::string> quoted(const std::string &command) {
      std::vector<std::string> out;
      for (auto open = command.find('"'); open != std::string::npos; open = command.find('"', open)) {
        const auto close = command.find('"', open + 1);
        if (close == std::string::npos) {
          break;
        }
        out.push_back(command.substr(open + 1, close - open - 1));
        open = close + 1;
      }
      return out;
    }

    ke::host_t host() {
      ke::host_t host;
      host.helper = helper();
      host.runtime_copy = copy();
      host.holds_capability = [this](const fs::path &path) {
        return capabilities.contains(path);
      };
      host.in_group = [this](const ke::account_t &account) {
        return member || login_gives(account.name);
      };
      host.session_group = [this](const ke::account_t &) {
        return session;
      };
      host.run = [this](const std::string &, const std::string &command) {
        commands.push_back(command);
        if (std::any_of(failing.begin(), failing.end(), [&](const std::string &prefix) {
              return command.starts_with(prefix);
            })) {
          return false;
        }
        if (command.starts_with("usermod")) {
          // The database changes at once; the running session does not.
          member = true;
        }
        if (command.starts_with("cp -a ")) {
          const auto args = quoted(command);
          std::error_code ec;
          return args.size() == 2 && fs::copy_file(args[0], args[1], fs::copy_options::overwrite_existing, ec) && !ec;
        }
        if (command.starts_with("mv -f ")) {
          const auto args = quoted(command);
          std::error_code ec;
          fs::rename(args.at(0), args.at(1), ec);
          return !ec;
        }
        if (command.starts_with("groupdel ")) {
          // groupdel takes the group's entry out of /etc/group, and out of /etc/gshadow where it has
          // one, and fails when /etc/group has none.
          if (kms_lines().empty()) {
            return false;
          }
          for (const auto &file : {etc_group(), gshadow()}) {
            if (!fs::exists(file)) {
              continue;
            }
            const auto text = read(file);
            std::string kept;
            for (std::size_t at = 0; at < text.size();) {
              const auto end = text.find('\n', at);
              const auto line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
              if (!line.starts_with("polaris-kms:")) {
                kept += line;
              }
              at = end == std::string::npos ? text.size() : end + 1;
            }
            write(file, kept);
          }
          return !groupdel_fails_after_removing;
        }
        return true;
      };
      host.hand_to = [this](const fs::path &path, const ke::account_t &) {
        handed.push_back(path);
      };
      host.lingering = [this](const ke::account_t &) {
        return lingering;
      };
      host.service_running = [this](const ke::account_t &, const fs::path &binary) {
        return binary == helper() ? service : ke::service_run_e::other;
      };
      host.configured_capture = [this](const ke::account_t &) {
        return capture;
      };
      host.ostree_booted = [this] {
        return rpm_ostree;
      };
      host.group_file = etc_group();
      host.gshadow_file = gshadow();
      host.image_group_file = image_group();
      host.userdb_dir = userdb();
      host.nsswitch = [this]() -> std::optional<std::string> {
        return userdb_in_nss ? nsswitch_conf : "passwd:     files altfiles\ngroup:      files altfiles\n";
      };
      host.own_by_root = [this](const fs::path &path) {
        rooted.push_back(path);
        return true;
      };
      host.account_exists = [this](const std::string &name) {
        return !no_account.contains(name);
      };
      host.primary_group_of = [this](std::uint32_t gid) -> std::optional<std::string> {
        if (primary && primary->first == gid) {
          return primary->second;
        }
        return std::nullopt;
      };
      return host;
    }
  };

  /// A /proc with the processes a test names, and nothing else.
  struct fake_proc_t {
    fs::path root = make_scratch();

    fake_proc_t(const fake_proc_t &) = delete;
    fake_proc_t &operator=(const fake_proc_t &) = delete;
    fake_proc_t() = default;

    ~fake_proc_t() {
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    void process(int pid, const std::string &name, std::uint32_t uid, const std::string &groups, const std::string &cmdline) {
      const auto dir = root / std::to_string(pid);
      write(
        dir / "status",
        "Name:\t" + name + "\nUmask:\t0022\nState:\tS (sleeping)\n"
                           "Uid:\t" +
          std::to_string(uid) + "\t" + std::to_string(uid) + "\t" + std::to_string(uid) + "\t" + std::to_string(uid) +
          "\n"
          "Gid:\t" +
          std::to_string(uid) + "\t" + std::to_string(uid) + "\t" + std::to_string(uid) + "\t" + std::to_string(uid) +
          "\n"
          "Groups:\t" +
          groups + "\nVmPeak:\t   22556 kB\n"
      );
      write(dir / "cmdline", cmdline);
    }

    void user_manager(int pid, std::uint32_t uid, const std::string &groups) {
      process(pid, "systemd", uid, groups, std::string {"/usr/lib/systemd/systemd\0--user\0", 32});
    }

    /// A process in a cgroup, whose exe link names what the kernel says it runs.
    void running(int pid, std::uint32_t uid, const std::string &cgroup, const std::string &exe) {
      process(pid, fs::path {exe}.filename().string(), uid, std::to_string(uid), exe + std::string {"\0", 1});
      write(root / std::to_string(pid) / "cgroup", cgroup);
      fs::create_symlink(exe, root / std::to_string(pid) / "exe");
    }
  };
}  // namespace

TEST(KmsEnableTests, ProcStatusGivesTheGroupsTheKernelChecks) {
  const auto status = ke::parse_process_status(
    "Name:\tsystemd\n"
    "Uid:\t1000\t1000\t1000\t1000\n"
    "Gid:\t1000\t1000\t1000\t1000\n"
    "Groups:\t6 10 18 39 957 \n"
  );
  EXPECT_EQ(status.name, "systemd");
  EXPECT_EQ(status.real_uid, 1000u);
  EXPECT_TRUE(status.holds(957)) << "a supplementary group";
  EXPECT_TRUE(status.holds(1000)) << "the filesystem gid counts as well as the supplementary groups";
  EXPECT_FALSE(status.holds(958));

  const auto no_groups = ke::parse_process_status("Name:\tsystemd\nUid:\t1000\t1000\t1000\t1000\nGid:\t1000\t1000\t1000\t1000\nGroups:\t\n");
  EXPECT_FALSE(no_groups.holds(957));
}

TEST(KmsEnableTests, OnlyTheAccountsOwnServiceManagerDecides) {
  fake_proc_t proc;
  // The system manager, somebody else's manager with the group, and one of the account's own
  // processes started after a login that already has it: none of them is what the service inherits.
  proc.process(1, "systemd", 0, "", std::string {"/usr/lib/systemd/systemd\0--switched-root\0--system\0", 50});
  proc.user_manager(500, 1001, "957 1001");
  proc.process(900, "bash", streamer_uid, "957 1000", std::string {"bash\0", 5});
  write(proc.root / "self/status", "Name:\tsystemd\nUid:\t1000\t1000\t1000\t1000\nGroups:\t957\n");

  EXPECT_EQ(ke::user_manager_group(proc.root, streamer_uid, kms_gid), ke::session_group_e::no_manager);

  proc.user_manager(982, streamer_uid, "6 10 1000");
  EXPECT_EQ(ke::user_manager_group(proc.root, streamer_uid, kms_gid), ke::session_group_e::not_live)
    << "the manager started before usermod, so the group reaches no user service yet";

  proc.user_manager(982, streamer_uid, "6 10 957 1000");
  EXPECT_EQ(ke::user_manager_group(proc.root, streamer_uid, kms_gid), ke::session_group_e::live);

  EXPECT_EQ(ke::user_manager_group(proc.root / "missing", streamer_uid, kms_gid), ke::session_group_e::no_manager);
}

TEST(KmsEnableTests, EnableKmsWithTheGroupLivePointsTheServiceAtTheHelper) {
  fake_host_t fake;
  fake.install_helper();

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_NE(read(fake.active()).find("ExecStart=\nExecStart=" + fake.helper().string() + "\n"), std::string::npos);
  EXPECT_FALSE(fs::exists(fake.parked()));
  EXPECT_TRUE(fake.commands.empty()) << "already a member, so nothing to add";
  EXPECT_NE(outcome.summary.find("DRM/KMS capture is on"), std::string::npos);
  EXPECT_NE(std::find(fake.handed.begin(), fake.handed.end(), fake.active()), fake.handed.end()) << "written as root into the account's home";
}

TEST(KmsEnableTests, EnableKmsBeforeTheGroupIsLiveParksTheDropIn) {
  fake_host_t fake;
  fake.install_helper();
  fake.member = false;
  fake.session = ke::session_group_e::not_live;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  ASSERT_EQ(fake.commands.size(), 1u);
  EXPECT_TRUE(fake.ran(R"(usermod -aG "polaris-kms" "streamer")"));
  EXPECT_FALSE(fs::exists(fake.active())) << "an active drop-in here is a service that cannot start (203/EXEC)";
  EXPECT_NE(read(fake.parked()).find("ExecStart=" + fake.helper().string()), std::string::npos);
  EXPECT_NE(outcome.summary.find("joined the polaris-kms group just now"), std::string::npos);
  EXPECT_NE(outcome.summary.find("log out and back in, then run\n  sudo -H polaris --setup-host --enable-kms\nagain"), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("safe to run more than once;\nsudo -H polaris --setup-host on its own finishes it too."), std::string::npos);
}

TEST(KmsEnableTests, ParkingTakesAwayTheDropInThatStoppedTheService) {
  // What 1.4.13 left on a host: a member whose session predates the group, and an active drop-in.
  fake_host_t fake;
  fake.install_helper();
  fake.session = ke::session_group_e::not_live;
  fake.write_active_drop_in();

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(fake.parked()));
  EXPECT_NE(outcome.summary.find("its session started before that"), std::string::npos);
  EXPECT_NE(outcome.summary.find("Removed " + fake.active().string() + ", which pointed the service at the helper\nbefore its session could execute it."), std::string::npos)
    << outcome.summary;
  // Already a member, so a logout may already have been tried and left the manager running.
  EXPECT_NE(outcome.summary.find("an SSH login counts"), std::string::npos);
  // systemd keeps the ExecStart it read until a reload, so the service stays down without these.
  EXPECT_NE(outcome.summary.find("Once reloaded, the service runs the packaged binary again.\n"
                                 "Reload and restart it now, as streamer:\n"
                                 "  systemctl --user daemon-reload\n"
                                 "  systemctl --user restart polaris\n"),
            std::string::npos)
    << outcome.summary;
  // It was not starting at all, so "the way it does now" is not a way to carry on.
  EXPECT_EQ(outcome.summary.find("capture carries on the way it does now"), std::string::npos) << outcome.summary;
}

TEST(KmsEnableTests, ParkingOnADownedOldRecipeHostAlsoRetiresTheDropInForTheDeletedCopy) {
  // A Bazzite host that 1.4.13's plain --setup-host moved off the copy while the group was not live:
  // 20-polaris-kms.conf points at a helper the session cannot execute, the copy is gone, and the old
  // recipe's 10-bazzite-kms.conf still names it. Removing only the first leaves the second in charge.
  fake_host_t fake;
  fake.install_helper();
  fake.session = ke::session_group_e::not_live;
  fake.write_recipe_drop_in();
  fake.write_active_drop_in();
  ASSERT_FALSE(fs::exists(fake.copy()));

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.recipe_drop_in())) << "left behind, it is a service that execs a file that is gone (203/EXEC)";
  EXPECT_FALSE(uu::effective_exec_override(ke::drop_in_dir(fake.account)).active());
  EXPECT_NE(outcome.summary.find("Removed " + fake.recipe_drop_in().string() + ", which pointed the service at " + fake.copy().string() + ",\na copy that is no longer there."), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("the service runs the packaged binary again"), std::string::npos);
  EXPECT_NE(outcome.summary.find("systemctl --user daemon-reload"), std::string::npos);
}

TEST(KmsEnableTests, ParkingLeavesTheOldRecipesDropInWhileItsCopyStillCaptures) {
  // The same drop-ins with the copy still there: beneath the helper's, the copy is what can capture.
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.session = ke::session_group_e::not_live;
  fake.write_recipe_drop_in();
  fake.write_active_drop_in();

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(fake.recipe_drop_in()));
  EXPECT_TRUE(fs::exists(fake.copy()));
  EXPECT_NE(outcome.summary.find("Once reloaded, the service runs " + fake.copy().string() + ", which " + fake.recipe_drop_in().string() + " names"), std::string::npos)
    << outcome.summary;
}

TEST(KmsEnableTests, WhileLingeringOnlyARebootBringsTheGroupIn) {
  // Lingering keeps the service manager from boot to shutdown, so "log out and back in" would
  // leave the group exactly as missing as before. Headless boot is one way to linger, not the only
  // one: pc-papi lingers for other user services and has no headless boot at all.
  fake_host_t fake;
  fake.install_helper();
  fake.session = ke::session_group_e::not_live;
  fake.lingering = true;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked);
  EXPECT_NE(outcome.summary.find("Lingering (loginctl enable-linger, which headless boot turns on) keeps the service manager\n"
                                 "for streamer running from boot to shutdown"),
            std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("Headless boot keeps"), std::string::npos);
  EXPECT_NE(outcome.summary.find("To finish, reboot, then run\n  sudo -H polaris --setup-host --enable-kms\nagain"), std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("log out and back in, then run"), std::string::npos);
}

TEST(KmsEnableTests, LingeringCountsTheLingerFileAndAHeadlessBootThisRunTurnsOn) {
  fake_host_t fake;
  const auto linger = fake.root / "var/lib/systemd/linger";
  fs::create_directories(linger);

  EXPECT_FALSE(ke::lingers(linger, "streamer", false));
  // --enable-kms --enable-headless-boot: the headless boot step runs loginctl enable-linger after
  // DRM/KMS setup, so by the time anyone reads the advice, a logout no longer restarts the manager.
  EXPECT_TRUE(ke::lingers(linger, "streamer", true));
  write(linger / "streamer", "");
  EXPECT_TRUE(ke::lingers(linger, "streamer", false));
  EXPECT_FALSE(ke::lingers(linger, "someone-else", false));
}

TEST(KmsEnableTests, RunningAgainAfterTheLoginTurnsTheParkedDropInOn) {
  fake_host_t fake;
  fake.install_helper();
  fake.member = false;
  fake.session = ke::session_group_e::not_live;

  ASSERT_EQ(ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::parked);
  const auto parked_once = read(fake.parked());
  ASSERT_EQ(ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::parked)
    << "still no login, so still parked";
  EXPECT_EQ(read(fake.parked()), parked_once);
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_EQ(fake.commands.size(), 1u) << "usermod ran once; the second run found the account already a member";

  fake.session = ke::session_group_e::live;
  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host");
  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.parked())) << "turned on, not left behind to be found again";
  EXPECT_NE(outcome.summary.find("replaces the drop-in an earlier run parked"), std::string::npos);

  ASSERT_EQ(ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host").result, ke::result_e::on);
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.parked()));
}

TEST(KmsEnableTests, NoRunningSessionParksRatherThanGuesses) {
  fake_host_t fake;
  fake.install_helper();
  fake.session = ke::session_group_e::no_manager;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked);
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_NE(outcome.summary.find("No session is running for streamer"), std::string::npos);
  EXPECT_NE(outcome.summary.find("log in as streamer, then run"), std::string::npos);
}

TEST(KmsEnableTests, EnableKmsWithoutAUsableHelperChangesNothing) {
  fake_host_t fake;
  fake.member = false;
  fake.session = ke::session_group_e::not_live;

  auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_NE(outcome.refusal.find("needs the polaris-kms package"), std::string::npos);

  write(fake.helper(), "helper");
  outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_NE(outcome.refusal.find("carries no cap_sys_admin"), std::string::npos);

  EXPECT_TRUE(fake.commands.empty());
  EXPECT_FALSE(fs::exists(ke::drop_in_dir(fake.account)));
}

TEST(KmsEnableTests, SetupHostWithTheGroupLiveRetiresTheOldRecipesCopy) {
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();

  const auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.copy()));
  EXPECT_TRUE(fake.ran("setcap -r \"" + fake.exe().string() + "\""));
  EXPECT_FALSE(outcome.copy_refreshed);
}

TEST(KmsEnableTests, SetupHostBeforeTheGroupIsLiveKeepsTheCopyThatCapturesToday) {
  // A plain `sudo -H polaris --setup-host`, which postinst prints, on a host still on the old recipe.
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.member = false;
  fake.session = ke::session_group_e::not_live;

  const auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_TRUE(fs::exists(fake.copy())) << "the copy is the only thing here that can capture until the login";
  EXPECT_FALSE(fake.ran("setcap -r")) << "no capability comes off anything yet";
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(fake.parked()));
  EXPECT_NE(outcome.summary.find("log out and back in, then run\n  sudo -H polaris --setup-host\nagain"), std::string::npos) << outcome.summary;
  EXPECT_EQ(outcome.summary.find("on its own finishes it too"), std::string::npos) << "it is already the plain command";
  EXPECT_NE(outcome.summary.find("removes that copy"), std::string::npos);

  // After the login the same command finishes the move.
  fake.session = ke::session_group_e::live;
  const auto finished = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);
  ASSERT_EQ(finished.result, ke::result_e::on) << finished.refusal;
  EXPECT_FALSE(fs::exists(fake.copy()));
  EXPECT_FALSE(fs::exists(fake.parked()));
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_TRUE(fake.ran("setcap -r \"" + fake.exe().string() + "\""));
}

TEST(KmsEnableTests, AParkedMoveStillRefreshesACopyThatFellBehind) {
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.session = ke::session_group_e::not_live;

  const auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), true);

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_TRUE(outcome.copy_refreshed);
  EXPECT_TRUE(fake.ran("install -D -m 0755 \"" + fake.exe().string() + "\" \"" + fake.copy().string() + "\""));
  EXPECT_TRUE(fake.ran("setcap cap_sys_admin+ep \"" + fake.copy().string() + "\""));
  EXPECT_FALSE(fake.ran("setcap -r"));
}

TEST(KmsEnableTests, WithoutTheHelperSetupHostOnlyRefreshesAStaleCopy) {
  fake_host_t fake;
  fake.follow_the_old_recipe();

  auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);
  EXPECT_EQ(outcome.result, ke::result_e::unchanged);
  EXPECT_TRUE(fake.commands.empty());

  outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), true);
  EXPECT_EQ(outcome.result, ke::result_e::unchanged);
  EXPECT_TRUE(outcome.copy_refreshed);
  EXPECT_TRUE(fs::exists(fake.copy()));
  EXPECT_FALSE(fs::exists(ke::drop_in_dir(fake.account)));
}

TEST(KmsEnableTests, MovingOffTheCopyTakesTheRecipesDropInWithIt) {
  // Left behind, 10-bazzite-kms.conf names a copy that is gone, and it takes over the moment
  // 20-polaris-kms.conf goes, which --disable-kms does.
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.write_recipe_drop_in();

  const auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.copy()));
  EXPECT_FALSE(fs::exists(fake.recipe_drop_in()));
  EXPECT_EQ(uu::effective_exec_override(ke::drop_in_dir(fake.account)).binary, fake.helper());
  EXPECT_NE(outcome.summary.find("Moved DRM/KMS capture off " + fake.copy().string()), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("Removed " + fake.recipe_drop_in().string() + ", the old recipe's drop-in"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("nothing to re-run after one"), std::string::npos);
}

TEST(KmsEnableTests, AMoveWhoseLastStepFailsStillSaysWhatItChanged) {
  // By the time setcap -r fails, the service points at the helper and the copy is gone; a failed
  // host setup never reaches its summary, so the failure has to carry it.
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.write_recipe_drop_in();
  fake.failing.push_back("setcap -r");

  const auto outcome = ke::move_off_runtime_copy(fake.account, fake.host(), fake.exe(), false);

  ASSERT_EQ(outcome.result, ke::result_e::failed);
  const auto report = ke::failure_report(outcome);
  EXPECT_EQ(report.find("Could not remove cap_sys_admin from " + fake.exe().string()), 0u) << report;
  EXPECT_NE(report.find("Pointed the polaris user service at " + fake.helper().string()), std::string::npos) << report;
  EXPECT_NE(report.find("systemctl --user daemon-reload"), std::string::npos) << report;
  EXPECT_NE(report.find("Removed " + fake.copy().string()), std::string::npos) << report;

  // Parked, and then the copy could not be refreshed: the parked drop-in is still worth knowing about.
  fake_host_t parked;
  parked.install_helper();
  parked.follow_the_old_recipe();
  parked.session = ke::session_group_e::not_live;
  parked.failing.push_back("install -D");
  const auto stuck = ke::move_off_runtime_copy(parked.account, parked.host(), parked.exe(), true);
  ASSERT_EQ(stuck.result, ke::result_e::failed);
  EXPECT_NE(ke::failure_report(stuck).find("The drop-in waits at " + parked.parked().string()), std::string::npos) << ke::failure_report(stuck);

  // Nothing done, nothing more to say.
  ke::outcome_t refused;
  refused.refusal = "why\n";
  EXPECT_EQ(ke::failure_report(refused), "why\n");
}

TEST(KmsEnableTests, PlainSetupHostParksTheDropIn1413WroteBeforeTheGroupWasLive) {
  // 1.4.13's --enable-kms wrote the drop-in active at once. On a host still in that state a plain
  // `sudo -H polaris --setup-host` said "nothing to do" while the service failed with 203/EXEC.
  fake_host_t fake;
  fake.install_helper();
  fake.session = ke::session_group_e::not_live;
  fake.write_active_drop_in();

  const auto facts = ke::read_facts({}, &fake.account, fake.host());
  EXPECT_TRUE(facts.helper_unreachable);
  EXPECT_FALSE(facts.parked);
  ASSERT_EQ(ke::setup_step(facts), ke::setup_step_e::settle) << "not nothing to do";
  EXPECT_NE(ke::waiting_notice(facts, fake.account, fake.host()).find("status=203/EXEC"), std::string::npos);

  const auto outcome = ke::settle(fake.account, fake.host());

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(fake.parked()));
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_NE(outcome.summary.find("systemctl --user daemon-reload"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("log out and back in, then run\n  sudo -H polaris --setup-host\nagain"), std::string::npos) << outcome.summary;

  // Once it is parked, the next plain run is the one that finishes it.
  const auto after = ke::read_facts({}, &fake.account, fake.host());
  EXPECT_TRUE(after.parked);
  EXPECT_FALSE(after.helper_unreachable);
  EXPECT_EQ(ke::setup_step(after), ke::setup_step_e::settle);
}

TEST(KmsEnableTests, PlainSetupHostTurnsAParkedDropInOnAfterTheLogin) {
  fake_host_t fake;
  fake.install_helper();
  fake.member = false;
  fake.session = ke::session_group_e::not_live;
  ASSERT_EQ(ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::parked);

  // Still no login: it stays parked, and saying so is not a failure.
  auto outcome = ke::settle(fake.account, fake.host());
  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));

  fake.session = ke::session_group_e::live;
  const auto facts = ke::read_facts({}, &fake.account, fake.host());
  ASSERT_EQ(ke::setup_step(facts), ke::setup_step_e::settle);
  outcome = ke::settle(fake.account, fake.host());
  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.parked()));
  EXPECT_EQ(fake.commands.size(), 1u) << "the usermod --enable-kms ran; the plain runs added nothing";

  // Done: the next plain run has nothing to settle.
  EXPECT_EQ(ke::setup_step(ke::read_facts({}, &fake.account, fake.host())), ke::setup_step_e::none);
  EXPECT_EQ(ke::settle(fake.account, fake.host()).result, ke::result_e::unchanged);
}

TEST(KmsEnableTests, PlainSetupHostNeverAddsTheAccountToTheGroup) {
  // Someone took the account out of polaris-kms on purpose. The command every install prints must
  // not put it back; that is what --enable-kms is asked for.
  fake_host_t fake;
  fake.install_helper();
  write(fake.parked(), "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");
  fake.member = false;
  fake.session = ke::session_group_e::live;

  const auto outcome = ke::settle(fake.account, fake.host());

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_TRUE(fs::exists(fake.parked()));
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_NE(outcome.summary.find("streamer is not in the polaris-kms group"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("sudo -H polaris --setup-host --enable-kms"), std::string::npos);
  EXPECT_NE(outcome.summary.find("sudo -H polaris --setup-host --disable-kms"), std::string::npos);
}

TEST(KmsEnableTests, PlainSetupHostLeavesAParkedDropInWhenTheHelperIsGone) {
  // polaris-kms was removed after the drop-in was parked. The plain run used to fail host setup as a
  // whole over it, telling someone who ran the package's own step to install a package.
  fake_host_t fake;
  write(fake.parked(), "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");

  const auto outcome = ke::settle(fake.account, fake.host());

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_TRUE(outcome.refusal.empty());
  EXPECT_TRUE(fs::exists(fake.parked()));
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_NE(outcome.summary.find(fake.helper().string() + " is not installed"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("--disable-kms"), std::string::npos);
}

TEST(KmsEnableTests, OnlyAManagerThatCannotExecuteTheHelperNeedsSettling) {
  fake_host_t fake;
  fake.install_helper();
  fake.write_active_drop_in();

  EXPECT_FALSE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable) << "the group is live: capture works";

  // No manager yet: the next one starts with what the account database says.
  fake.session = ke::session_group_e::no_manager;
  EXPECT_FALSE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable);
  fake.member = false;
  EXPECT_TRUE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable);

  // An uninstalled helper is the missing-binary advice's case, with its own two ways out.
  fake.session = ke::session_group_e::not_live;
  fs::remove(fake.helper());
  EXPECT_FALSE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable);

  // A drop-in of someone's own that names the helper is not one host setup wrote.
  fake.install_helper();
  fs::remove(fake.active());
  write(ke::drop_in_dir(fake.account) / "30-mine.conf", "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");
  EXPECT_FALSE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable);

  EXPECT_FALSE(ke::read_facts({}, nullptr, fake.host()).helper_unreachable) << "no account, nothing to read";
}

TEST(KmsEnableTests, NothingToDoAndTheStepTakenAreOneDecision) {
  using step = ke::setup_step_e;
  EXPECT_EQ(ke::setup_step({}), step::none);
  EXPECT_EQ(ke::setup_step({.parked = true}), step::settle);
  EXPECT_EQ(ke::setup_step({.helper_unreachable = true}), step::settle);
  EXPECT_EQ(ke::setup_step({.runtime_copy_in_use = true, .parked = true}), step::move_off_copy) << "the move finishes a parked drop-in itself";
  EXPECT_EQ(ke::setup_step({.enable_kms = true, .runtime_copy_in_use = true}), step::enable);
  // Refreshing or moving the copy would put back what --disable-kms was asked to take away.
  EXPECT_EQ(ke::setup_step({.disable_kms = true, .runtime_copy_in_use = true, .parked = true}), step::disable);
}

TEST(KmsEnableTests, DisableKmsTakesEveryDropInThatWouldTakeOver) {
  // 1.4.13 moved this host off the copy and left the old recipe's drop-in naming it. Removing only
  // 20-polaris-kms.conf handed the service to that drop-in, which cannot exec (203/EXEC), while the
  // summary said the service ran the packaged binary again.
  fake_host_t fake;
  fake.install_helper();
  write(fake.exe(), "packaged");
  fake.write_recipe_drop_in();
  fake.write_active_drop_in();

  const auto outcome = ke::disable(&fake.account, fake.host(), fake.exe());

  ASSERT_EQ(outcome.result, ke::result_e::off) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.recipe_drop_in()));
  EXPECT_FALSE(uu::effective_exec_override(ke::drop_in_dir(fake.account)).active());
  EXPECT_NE(outcome.summary.find("Once reloaded, the service runs the packaged binary again."), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("systemctl --user daemon-reload"), std::string::npos);
  EXPECT_NE(outcome.summary.find("DRM/KMS capture is off"), std::string::npos);
}

TEST(KmsEnableTests, DisableKmsKeepsSomeoneElsesDropInAndSaysWhatRuns) {
  fake_host_t fake;
  fake.install_helper();
  write(fake.exe(), "packaged");
  const auto mine = fake.root / "home/streamer/build/polaris";
  write(mine, "a build of my own");
  fs::permissions(mine, fs::perms::owner_all, fs::perm_options::add);
  const auto my_drop_in = ke::drop_in_dir(fake.account) / "10-my-build.conf";
  write(my_drop_in, "[Service]\nExecStart=\nExecStart=" + mine.string() + "\n");
  fake.write_active_drop_in();

  const auto outcome = ke::disable(&fake.account, fake.host(), fake.exe());

  ASSERT_EQ(outcome.result, ke::result_e::off) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(my_drop_in));
  EXPECT_NE(outcome.summary.find("Once reloaded, the service runs " + mine.string() + ", which " + my_drop_in.string() + " names"), std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("packaged binary again"), std::string::npos);
  EXPECT_EQ(outcome.summary.find("cannot start"), std::string::npos);
}

TEST(KmsEnableTests, DisableKmsRemovesAParkedDropInAndEveryOldPiece) {
  fake_host_t fake;
  fake.install_helper();
  fake.follow_the_old_recipe();
  fake.write_recipe_drop_in();
  write(fake.parked(), "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");

  const auto outcome = ke::disable(&fake.account, fake.host(), fake.exe());

  ASSERT_EQ(outcome.result, ke::result_e::off) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.parked())) << "left behind, the next --setup-host would turn capture back on";
  EXPECT_FALSE(fs::exists(fake.recipe_drop_in()));
  EXPECT_FALSE(fs::exists(fake.copy()));
  EXPECT_TRUE(fake.ran("setcap -r \"" + fake.exe().string() + "\""));

  fake_host_t untouched;
  write(untouched.exe(), "packaged");
  const auto nothing = ke::disable(&untouched.account, untouched.host(), untouched.exe());
  EXPECT_EQ(nothing.result, ke::result_e::unchanged);
  EXPECT_NE(nothing.summary.find("Nothing to remove"), std::string::npos);
  EXPECT_TRUE(untouched.commands.empty());
}

TEST(KmsEnableTests, HostSetupRunsTheRealSeamsThroughOneDecision) {
  // The decisions above are only as good as what host setup hands them. These are the lines that
  // made a stand in of /proc, lingering and "nothing to do" possible to get wrong unseen.
  const auto source = read(fs::path {POLARIS_SOURCE_DIR} / "src/entry_handler.cpp");
  ASSERT_FALSE(source.empty());

  EXPECT_NE(source.find("return platf::kms_enable::user_manager_group(\"/proc\", account.uid, gr->gr_gid);"), std::string::npos)
    << "the group check reads the running manager";
  EXPECT_NE(source.find("return platf::kms_enable::lingers(\"/var/lib/systemd/linger\", account.name, enabling_headless_boot);"), std::string::npos);
  EXPECT_NE(source.find("const auto kms_host = kms_setup_host(enable_headless_boot);"), std::string::npos)
    << "a headless boot turned on in the same run lingers by the time anyone reads the advice";
  EXPECT_NE(source.find("if (!headless_boot_requested && kms_step == platf::kms_enable::setup_step_e::none && udev_from_package"), std::string::npos)
    << "nothing to do only when the DRM/KMS decision says so";
  EXPECT_NE(source.find("ok &= take_kms_step(platf::kms_enable::settle(*kms_account, kms_host));"), std::string::npos);
  EXPECT_EQ(source.find("platf::kms_enable::enable(*kms_account, kms_host, \"sudo -H polaris --setup-host\")"), std::string::npos)
    << "a plain run settles; it does not run --enable-kms, which adds the account to the group";
  EXPECT_NE(source.find("service_override_advice.clear();"), std::string::npos)
    << "the copy's own advice does not outlive the move off the copy";
  EXPECT_NE(source.find("return platf::kms_enable::user_service_running(\"/proc\", account.uid, binary);"), std::string::npos)
    << "whether the service already runs the helper is read from the service's own processes";
  EXPECT_NE(source.find("platf::kms_enable::read_small_file(account.home / \".config/polaris/polaris.conf\")"), std::string::npos)
    << "the capture the summary names is the account's own";
}

TEST(KmsEnableTests, EnableKmsOnAServiceAlreadyRunningTheHelperNeedsNoReload) {
  // A host set up for DRM/KMS whose service runs the helper already. Running --enable-kms again used
  // to rewrite the drop-in and ask for a daemon-reload and a restart that changed nothing.
  fake_host_t fake;
  fake.install_helper();
  write(fake.active(), "# kept exactly as it was\n[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");
  fake.service = ke::service_run_e::runs;
  const auto written = read(fake.active());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_NE(outcome.summary.find("The polaris user service already runs " + fake.helper().string() + " (" + fake.active().string() + "),\n"
                                 "so nothing needs reloading or restarting.\n"),
            std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("daemon-reload"), std::string::npos) << outcome.summary;
  EXPECT_EQ(outcome.summary.find("still runs the old command"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("DRM/KMS capture is on"), std::string::npos);
  // A rewrite alone makes systemd ask for a daemon-reload, and would have dropped the first line.
  EXPECT_EQ(read(fake.active()), written);
  EXPECT_EQ(std::find(fake.handed.begin(), fake.handed.end(), fake.active()), fake.handed.end()) << "nothing written, nothing to hand back";
}

TEST(KmsEnableTests, APointedServiceThatRunsSomethingElseStillGetsTheReloadSteps) {
  // The drop-in is right, and the service started before it.
  fake_host_t fake;
  fake.install_helper();
  fake.write_active_drop_in();

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_NE(outcome.summary.find("The polaris user service is already pointed at " + fake.helper().string() + " (" + fake.active().string() + "),\n"
                                 "but it is not running it now. Reload and restart it now, as streamer:\n"
                                 "  systemctl --user daemon-reload\n"
                                 "  systemctl --user restart polaris\n"),
            std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("nothing needs reloading"), std::string::npos) << outcome.summary;
}

TEST(KmsEnableTests, AServiceStillRunningAReplacedHelperGetsTheRestart) {
  // An update replaced the helper under a running service: the kernel names it "(deleted)", and the
  // service keeps the older copy until it restarts.
  fake_host_t fake;
  fake.install_helper();
  fake.write_active_drop_in();
  fake.service = ke::service_run_e::runs_replaced;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_NE(outcome.summary.find("but runs an older copy of it, which an update replaced. Reload and restart it now, as streamer:\n"
                                 "  systemctl --user daemon-reload\n"
                                 "  systemctl --user restart polaris\n"),
            std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find("nothing needs reloading"), std::string::npos) << outcome.summary;
}

TEST(KmsEnableTests, ADropInThisRunWritesAlwaysGetsTheReloadSteps) {
  // systemd reads a new drop-in only after a reload, whatever the service runs meanwhile.
  fake_host_t fake;
  fake.install_helper();
  fake.service = ke::service_run_e::runs;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_NE(outcome.summary.find("Pointed the polaris user service at " + fake.helper().string()), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("  systemctl --user daemon-reload\n  systemctl --user restart polaris\n"), std::string::npos) << outcome.summary;
  EXPECT_EQ(outcome.summary.find("nothing needs reloading"), std::string::npos) << outcome.summary;
}

TEST(KmsEnableTests, TurningKmsOnSaysWhenCaptureGoesAnotherWay) {
  // The helper only gives Polaris the capability. A host set to portal or kwin gives it up at
  // startup, and "DRM/KMS capture is on" sent someone to look for KMS in a stream that never uses it.
  const auto line_for = [](std::optional<std::string> capture) {
    fake_host_t fake;
    fake.install_helper();
    fake.capture = std::move(capture);
    const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
    EXPECT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
    return outcome.summary;
  };

  for (const auto *capture : {"kms", "drm"}) {
    const auto summary = line_for(std::string {capture});
    EXPECT_NE(summary.find("DRM/KMS capture is on, and an update cannot take it away again.\n"), std::string::npos) << capture;
  }
  // polaris.conf could not be read, so there is nothing to say about capture.
  EXPECT_NE(line_for(std::nullopt).find("DRM/KMS capture is on"), std::string::npos);

  for (const auto *capture : {"portal", "kwin"}) {
    const auto summary = line_for(std::string {capture});
    EXPECT_EQ(summary.find("DRM/KMS capture is on"), std::string::npos) << capture;
    EXPECT_NE(summary.find("The helper is ready, and an update cannot take it away again. But polaris.conf sets capture = " + std::string {capture} + ",\n"
                           "and for that Polaris gives the capability up at startup, because the portal and KWin refuse\n"
                           "a program that holds it. To capture through KMS, set capture = kms"),
              std::string::npos)
      << summary;
  }

  const auto autodetect = line_for(std::string {});
  EXPECT_NE(autodetect.find("But polaris.conf leaves capture on\nAutodetect, which uses KMS only when its search reaches it"), std::string::npos) << autodetect;
  const auto wlr = line_for(std::string {"wlr"});
  EXPECT_NE(wlr.find("so Polaris captures through that and not through KMS. To capture through KMS, set capture = kms"), std::string::npos) << wlr;
  EXPECT_NE(wlr.find("after choosing the stream mode, which sets capture\ntoo) and restart Polaris.\n"), std::string::npos) << wlr;
}

TEST(KmsEnableTests, OnlyTheServicesOwnProcessRunningTheBinaryCounts) {
  const fs::path helper {"/usr/libexec/polaris/polaris-kms"};
  const std::string service = "1:net_cls:/\n0::/user.slice/user-1000.slice/user@1000.service/app.slice/polaris.service\n";
  const std::string desktop = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-dev.polaris\\x2dstream.app.Polaris@7.service\n";

  {
    fake_proc_t proc;
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::other) << "nothing runs";

    proc.running(100, streamer_uid, desktop, helper.string());
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::other) << "a desktop launch never reads the drop-in";

    proc.running(101, streamer_uid + 1, service, helper.string());
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::other) << "another account's service";

    proc.running(102, streamer_uid, service, "/usr/bin/polaris");
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::other) << "the service runs the plain binary";
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, "/usr/bin/polaris"), ke::service_run_e::runs);

    proc.running(103, streamer_uid, service, helper.string() + " (deleted)");
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::runs_replaced) << "an update replaced the helper it runs";

    proc.running(104, streamer_uid, service, helper.string());
    EXPECT_EQ(ke::user_service_running(proc.root, streamer_uid, helper), ke::service_run_e::runs);
  }
  fake_proc_t empty;
  EXPECT_EQ(ke::user_service_running(empty.root / "missing", streamer_uid, helper), ke::service_run_e::other);
}

namespace {
  /// Every command an rpm-ostree host may be given: none of them adds a line to /etc/group.
  bool leaves_group_file_alone_or_removes_the_line(const std::string &command) {
    return command.starts_with("cp -a ") || command.starts_with("mv -f ") || command == R"(groupdel "polaris-kms")" ||
           command.starts_with("setcap ") || command.starts_with("install -D ");
  }

  /// What only --enable-kms may do on an rpm-ostree host: keep a copy, put a copy back, or take the line out.
  bool changes_groups(const std::string &command) {
    return (command.starts_with("cp -a \"") && command.find("/etc/group") != std::string::npos) || command.starts_with("mv -f ") ||
           command.starts_with("groupdel");
  }

  /// The lines of a group file other than polaris-kms's, which nothing here may change.
  std::string other_lines(const std::string &text) {
    std::string kept;
    for (std::size_t at = 0; at < text.size();) {
      const auto end = text.find('\n', at);
      const auto line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
      if (!line.starts_with("polaris-kms:")) {
        kept += line;
      }
      at = end == std::string::npos ? text.size() : end + 1;
    }
    return kept;
  }

  fs::perms mode_of(const fs::path &path) {
    return fs::status(path).permissions() & fs::perms::mask;
  }

  constexpr auto mode_0644 = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read;
  constexpr auto mode_0755 = fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec;
}  // namespace

TEST(KmsEnableTests, OnRpmOstreeEnableKmsJoinsThroughAUserdbMembershipFile) {
  // Bazzite with polaris-kms layered: the group is in /usr/lib/group alone. usermod would need a line
  // in /etc/group, and with that line rpm-ostree refuses every change, system updates included.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree();
  fake.session = ke::session_group_e::not_live;
  fs::create_directories(fake.userdb());
  fs::permissions(fake.userdb(), fs::perms::owner_all, fs::perm_options::replace);  // as Fedora's systemd ships it
  const auto group_before = read(fake.etc_group());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_TRUE(fake.commands.empty()) << "no usermod, no copy of the group line, nothing else run";
  EXPECT_EQ(read(fake.etc_group()), group_before) << "/etc/group is not written at all";
  EXPECT_EQ(read(fake.membership("streamer")), "{}\n") << "the empty JSON object nss-systemd(8) recommends";
  EXPECT_EQ(mode_of(fake.membership("streamer")), mode_0644);
  EXPECT_NE(std::find(fake.rooted.begin(), fake.rooted.end(), fake.membership("streamer")), fake.rooted.end()) << "root:root";
  EXPECT_EQ(mode_of(fake.userdb()), fs::perms::owner_all) << "a directory that is there keeps its mode";
  EXPECT_EQ(std::find(fake.rooted.begin(), fake.rooted.end(), fake.userdb()), fake.rooted.end());
  EXPECT_NE(outcome.summary.find("Gave streamer the polaris-kms group with " + fake.membership("streamer").string() + ",\nwhich systemd reads at login."), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("stop rpm-ostree from applying any change, system updates included."), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("joined the polaris-kms group just now"), std::string::npos) << outcome.summary;
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_TRUE(fs::exists(fake.parked()));

  // After the login the same command finishes, and leaves the file exactly as it is.
  fake.session = ke::session_group_e::live;
  const auto finished = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
  ASSERT_EQ(finished.result, ke::result_e::on) << finished.refusal;
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_EQ(finished.summary.find("Gave streamer"), std::string::npos) << finished.summary;
  EXPECT_TRUE(fs::exists(fake.active()));

  // A host with no /etc/userdb gets one the way userdbctl makes it.
  fake_host_t bare;
  bare.install_helper();
  bare.layer_on_rpm_ostree();
  ASSERT_EQ(ke::enable(bare.account, bare.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on);
  EXPECT_EQ(mode_of(bare.userdb()), mode_0755);
  EXPECT_NE(std::find(bare.rooted.begin(), bare.rooted.end(), bare.userdb()), bare.rooted.end());
  EXPECT_TRUE(fs::exists(bare.membership("streamer")));
}

TEST(KmsEnableTests, OnRpmOstreeEnableKmsTakesOutTheLineAnEarlierRunCopiedIntoEtcGroup) {
  // What --enable-kms left on Bazzite before: the line copied from /usr/lib/group, with the account
  // in it, and the service already on the helper. Every rpm-ostree change fails from then on.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\nwheel:x:10:streamer\nstreamer:x:1000:\npolaris-kms:x:959:streamer\n");
  fake.write_active_drop_in();
  fake.service = ke::service_run_e::runs;
  const auto group_before = read(fake.etc_group());
  ASSERT_TRUE(fake.host().in_group(fake.account));

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  const auto backup = fake.root / "etc/group.before-polaris";
  ASSERT_EQ(fake.commands.size(), 2u);
  EXPECT_EQ(fake.commands[0], "cp -a \"" + fake.etc_group().string() + "\" \"" + backup.string() + "\"");
  EXPECT_EQ(fake.commands[1], R"(groupdel "polaris-kms")");
  EXPECT_EQ(read(backup), group_before) << "the copy is the file as it was";
  EXPECT_TRUE(fake.kms_lines().empty());
  EXPECT_EQ(read(fake.etc_group()), other_lines(group_before)) << "every other line exactly as it was";
  EXPECT_EQ(read(fake.membership("streamer")), "{}\n");
  EXPECT_TRUE(fake.host().in_group(fake.account)) << "the account keeps the group, now through userdb";
  // Why, in plain words, with the error people search for.
  EXPECT_NE(outcome.summary.find(fake.etc_group().string() + " has a line for the polaris-kms group, which on this rpm-ostree host belongs in\n"), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("rpm-ostree refuses every change, system updates\nincluded, with \"Could not find group 'polaris-kms' in group file\"."), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("Took that line out with groupdel, and kept a copy at " + backup.string() + "."), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("streamer keeps the group through systemd's userdb instead: " + fake.membership("streamer").string() + ".\n"), std::string::npos)
    << outcome.summary;
  EXPECT_NE(outcome.summary.find("so nothing needs reloading or restarting"), std::string::npos) << "the running session still holds the group";

  // Done: the next run changes nothing and says nothing about a line.
  const auto again = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
  ASSERT_EQ(again.result, ke::result_e::on) << again.refusal;
  EXPECT_EQ(fake.commands.size(), 2u);
  EXPECT_EQ(again.summary.find("has a line for the polaris-kms group"), std::string::npos) << again.summary;
  EXPECT_EQ(ke::setup_step(ke::read_facts({}, &fake.account, fake.host())), ke::setup_step_e::none);
}

TEST(KmsEnableTests, OnRpmOstreeEnableKmsTakesOutALineCopiedByHandForEveryAccountItNames) {
  // Bazzite's group page and the 1.5.0 guide had people copy the line and run usermod by hand; a
  // copy of /etc/group from following the way out by hand is there already and stays untouched.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\nwheel:x:10:gamer,streamer\npolaris-kms:x:959:gamer\nstreamer:x:1000:\n");
  write(fake.root / "etc/group.before-polaris", "an earlier copy\n");
  fake.session = ke::session_group_e::not_live;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  const auto backup = fake.root / "etc/group.before-polaris.1";
  EXPECT_EQ(read(fake.root / "etc/group.before-polaris"), "an earlier copy\n");
  EXPECT_TRUE(fake.ran("cp -a \"" + fake.etc_group().string() + "\" \"" + backup.string() + "\""));
  EXPECT_TRUE(fake.kms_lines().empty());
  EXPECT_TRUE(fs::exists(fake.membership("gamer"))) << "everyone the line named keeps the group";
  EXPECT_TRUE(fs::exists(fake.membership("streamer"))) << "and the account asking joins it";
  EXPECT_NE(outcome.summary.find("gamer keeps the group through systemd's userdb instead"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("Gave streamer the polaris-kms group with"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("joined the polaris-kms group just now"), std::string::npos) << outcome.summary;

  // A line with no member at all stops rpm-ostree just the same, and goes just the same.
  fake_host_t memberless;
  memberless.install_helper();
  memberless.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:977:\n");
  const auto cleared = ke::enable(memberless.account, memberless.host(), "sudo -H polaris --setup-host --enable-kms");
  ASSERT_EQ(cleared.result, ke::result_e::on) << cleared.refusal;
  EXPECT_TRUE(memberless.kms_lines().empty());
  EXPECT_TRUE(memberless.ran(R"(groupdel "polaris-kms")"));
  EXPECT_EQ(read(memberless.etc_group()), "root:x:0:\n");
}

TEST(KmsEnableTests, AMembershipThroughUserdbAloneCountsEverywhere) {
  // The way out run by hand: no line in /etc/group, one membership file. Membership is asked as
  // login asks it, so nothing here mistakes that for an account outside the group.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree();
  write(fake.membership("streamer"), "");
  const auto group_before = read(fake.etc_group());
  write(fake.parked(), "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");

  // A plain run after the login turns the parked drop-in on; it used to say streamer was not in the group.
  const auto facts = ke::read_facts({}, &fake.account, fake.host());
  EXPECT_FALSE(facts.group_line);
  ASSERT_EQ(ke::setup_step(facts), ke::setup_step_e::settle);
  const auto settled = ke::settle(fake.account, fake.host());
  ASSERT_EQ(settled.result, ke::result_e::on) << settled.refusal;
  EXPECT_EQ(settled.summary.find("is not in the polaris-kms group"), std::string::npos) << settled.summary;
  EXPECT_TRUE(fs::exists(fake.active()));

  // --enable-kms finds a member and writes nothing.
  const auto enabled = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
  ASSERT_EQ(enabled.result, ke::result_e::on) << enabled.refusal;
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_EQ(read(fake.membership("streamer")), "") << "a file that is there is left exactly as it is";
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_TRUE(fake.rooted.empty());

  // A plain run then has nothing to do, and with no manager running the next one gets the group.
  EXPECT_EQ(ke::setup_step(ke::read_facts({}, &fake.account, fake.host())), ke::setup_step_e::none);
  fake.session = ke::session_group_e::no_manager;
  EXPECT_FALSE(ke::read_facts({}, &fake.account, fake.host()).helper_unreachable);
}

TEST(KmsEnableTests, PlainSetupHostSaysTheLineStopsRpmOstreeAndLeavesIt) {
  // A plain run never changes anyone's groups, so it says what the line breaks and what removes it.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  fake.write_active_drop_in();
  const auto group_before = read(fake.etc_group());

  const auto facts = ke::read_facts({}, &fake.account, fake.host());
  EXPECT_TRUE(facts.group_line);
  ASSERT_EQ(ke::setup_step(facts), ke::setup_step_e::settle) << "not nothing to do";
  const auto notice = ke::waiting_notice(facts, fake.account, fake.host());
  EXPECT_NE(notice.find("Could not find group 'polaris-kms' in group file"), std::string::npos) << notice;
  EXPECT_NE(notice.find("Take it out with\n  sudo -H polaris --setup-host --enable-kms\n"), std::string::npos) << notice;

  const auto outcome = ke::settle(fake.account, fake.host());
  EXPECT_EQ(outcome.result, ke::result_e::unchanged) << outcome.refusal;
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_FALSE(fs::exists(fake.userdb()));
  EXPECT_NE(outcome.summary.find(fake.etc_group().string() + " has a line for the polaris-kms group"), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("system updates\nincluded, with \"Could not find group 'polaris-kms' in group file\"."), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("  sudo -H polaris --setup-host --enable-kms\n"), std::string::npos) << outcome.summary;

  // With a parked drop-in as well, the plain run settles it and still says so.
  write(fake.parked(), "[Service]\nExecStart=\nExecStart=" + fake.helper().string() + "\n");
  fs::remove(fake.active());
  fake.session = ke::session_group_e::not_live;
  const auto parked = ke::settle(fake.account, fake.host());
  EXPECT_EQ(parked.result, ke::result_e::parked) << parked.refusal;
  EXPECT_NE(parked.summary.find("Take it out with\n  sudo -H polaris --setup-host --enable-kms\n"), std::string::npos) << parked.summary;
  EXPECT_EQ(read(fake.etc_group()), group_before);
}

TEST(KmsEnableTests, DisableKmsRemovesTheMembershipFileByItsExactName) {
  fake_host_t fake;
  fake.install_helper();
  write(fake.exe(), "packaged");
  fake.layer_on_rpm_ostree();
  fake.write_active_drop_in();
  write(fake.membership("streamer"), "{}\n");
  write(fake.membership("gamer"), "{}\n");
  write(fake.userdb() / "streamer:wheel.membership", "{}\n");
  write(fake.userdb() / "streamer:polaris-kms.membership.bak", "mine\n");
  const auto group_before = read(fake.etc_group());

  const auto outcome = ke::disable(&fake.account, fake.host(), fake.exe());

  ASSERT_EQ(outcome.result, ke::result_e::off) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.membership("streamer")));
  EXPECT_TRUE(fs::exists(fake.membership("gamer"))) << "another account's membership is not this account's to undo";
  EXPECT_TRUE(fs::exists(fake.userdb() / "streamer:wheel.membership"));
  EXPECT_TRUE(fs::exists(fake.userdb() / "streamer:polaris-kms.membership.bak"));
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_NE(outcome.summary.find("Removed " + fake.membership("streamer").string() + ", the membership file that gave streamer the\npolaris-kms group through systemd's userdb.\n"), std::string::npos)
    << outcome.summary;

  // The membership file alone is still something to take off.
  fake_host_t only_file;
  write(only_file.exe(), "packaged");
  only_file.layer_on_rpm_ostree();
  write(only_file.membership("streamer"), "{}\n");
  const auto alone = ke::disable(&only_file.account, only_file.host(), only_file.exe());
  EXPECT_EQ(alone.result, ke::result_e::off) << alone.refusal;
  EXPECT_FALSE(fs::exists(only_file.membership("streamer")));
  EXPECT_EQ(alone.summary.find("Nothing to remove"), std::string::npos) << alone.summary;

  // A line in /etc/group stays; the summary says what it breaks and the two lines that remove it.
  fake_host_t with_line;
  write(with_line.exe(), "packaged");
  with_line.install_helper();
  with_line.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  with_line.write_active_drop_in();
  const auto line_before = read(with_line.etc_group());
  const auto kept = ke::disable(&with_line.account, with_line.host(), with_line.exe());
  EXPECT_EQ(kept.result, ke::result_e::off) << kept.refusal;
  EXPECT_EQ(read(with_line.etc_group()), line_before);
  EXPECT_TRUE(with_line.commands.empty());
  EXPECT_NE(kept.summary.find("--disable-kms leaves " + with_line.etc_group().string() + " alone. Take the line out, keeping a copy:\n"
                              "  sudo cp -a " +
                              with_line.etc_group().string() + " " + with_line.etc_group().string() + ".before-polaris\n"
                                                                                                     "  sudo groupdel polaris-kms\n"),
            std::string::npos)
    << kept.summary;
}

TEST(KmsEnableTests, WithoutSystemdInNsswitchEnableKmsRefusesAndChangesNothing) {
  // Login would never read a membership file, and /etc/group is the one place the group must not go.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree();
  fake.userdb_in_nss = false;
  const auto group_before = read(fake.etc_group());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_FALSE(fs::exists(fake.userdb()));
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_FALSE(fs::exists(fake.parked()));
  EXPECT_NE(outcome.refusal.find("decides an account's groups at login, and it does not name systemd:\n  group:      files altfiles\n"), std::string::npos)
    << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("  group:      files altfiles systemd\nand no initgroups line, then run sudo -H polaris --setup-host --enable-kms again."), std::string::npos)
    << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("DRM/KMS capture was left as it was."), std::string::npos) << outcome.refusal;

  // With the line there too, taking it out would take the group away with nothing to give it back.
  fake_host_t stuck;
  stuck.install_helper();
  stuck.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  stuck.userdb_in_nss = false;
  const auto stuck_before = read(stuck.etc_group());
  const auto refused = ke::enable(stuck.account, stuck.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  EXPECT_TRUE(stuck.commands.empty()) << "no copy, no groupdel";
  EXPECT_EQ(read(stuck.etc_group()), stuck_before);
  EXPECT_FALSE(fs::exists(stuck.root / "etc/group.before-polaris"));
  EXPECT_NE(refused.refusal.find("Could not find group 'polaris-kms' in group file"), std::string::npos) << refused.refusal;
  EXPECT_NE(refused.refusal.find(" and DRM/KMS capture were left as they were."), std::string::npos) << refused.refusal;
}

TEST(KmsEnableTests, ASystemdThatIgnoresMembershipFilesIsRefusedNotWorkedAround) {
  // systemd before 249 reads no membership file. The answer is the system's own: still not a member.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree();
  fake.userdb_reads_membership = false;
  const auto group_before = read(fake.etc_group());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_FALSE(fs::exists(fake.membership("streamer"))) << "what this run wrote is removed again";
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_EQ(read(fake.etc_group()), group_before);
  EXPECT_FALSE(fs::exists(fake.active()));
  EXPECT_NE(outcome.refusal.find("that takes systemd 249 or later"), std::string::npos) << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("Polaris does not fall back to " + fake.etc_group().string()), std::string::npos) << outcome.refusal;
}

TEST(KmsEnableTests, ARepairThatGroupdelRefusesKeepsTheCopyAndSaysSo) {
  // groupdel will not remove a group that is some account's primary group.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  fake.failing.push_back("groupdel");

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  const auto backup = fake.root / "etc/group.before-polaris";
  EXPECT_TRUE(fs::exists(backup));
  EXPECT_EQ(fake.kms_lines().size(), 1u);
  EXPECT_TRUE(fs::exists(fake.membership("streamer"))) << "written before the line was to go";
  EXPECT_NE(outcome.refusal.find("Could not take it out: groupdel failed, and the line above gives its exit status."), std::string::npos) << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("The copy is at " + backup.string() + ", and the membership files stay"), std::string::npos) << outcome.refusal;
  EXPECT_FALSE(fs::exists(fake.active()));

  // No copy, no change: the line stays and nothing else is tried.
  fake_host_t no_copy;
  no_copy.install_helper();
  no_copy.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  no_copy.failing.push_back("cp -a");
  const auto refused = ke::enable(no_copy.account, no_copy.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  ASSERT_EQ(no_copy.commands.size(), 1u);
  EXPECT_FALSE(fs::exists(no_copy.userdb()));
  EXPECT_NE(refused.refusal.find("Could not keep a copy of " + no_copy.etc_group().string()), std::string::npos) << refused.refusal;
}

TEST(KmsEnableTests, NoCommandEverAddsTheGroupToEtcGroupOnRpmOstree) {
  // Every way host setup can run on an rpm-ostree host, from every state these tests know.
  const std::vector<std::string> starts {
    "root:x:0:\nwheel:x:10:streamer\n",
    "root:x:0:\nwheel:x:10:streamer\npolaris-kms:x:959:streamer\n",
    "root:x:0:\npolaris-kms:x:977:\n",
  };
  const std::vector<ke::session_group_e> sessions {ke::session_group_e::live, ke::session_group_e::not_live, ke::session_group_e::no_manager};
  for (const auto &start : starts) {
    for (const auto session : sessions) {
      for (int run = 0; run < 5; ++run) {
        fake_host_t fake;
        fake.install_helper();
        write(fake.exe(), "packaged");
        fake.layer_on_rpm_ostree(start);
        fake.session = session;
        const auto host = fake.host();
        switch (run) {
          case 0:
            ke::enable(fake.account, host, "sudo -H polaris --setup-host --enable-kms");
            ke::enable(fake.account, host, "sudo -H polaris --setup-host --enable-kms");
            break;
          case 1:
            fake.write_active_drop_in();
            ke::settle(fake.account, host);
            break;
          case 2:
            fake.follow_the_old_recipe();
            ke::move_off_runtime_copy(fake.account, host, fake.exe(), true);
            break;
          case 3:
            fake.write_active_drop_in();
            ke::disable(&fake.account, host, fake.exe());
            break;
          case 4:
            fake.userdb_reads_membership = false;
            ke::enable(fake.account, host, "sudo -H polaris --setup-host --enable-kms");
            break;
        }
        for (const auto &command : fake.commands) {
          EXPECT_TRUE(leaves_group_file_alone_or_removes_the_line(command)) << command;
        }
        EXPECT_FALSE(fake.member) << "usermod never ran";
        const auto after = read(fake.etc_group());
        EXPECT_EQ(other_lines(after), other_lines(start)) << "run " << run;
        EXPECT_LE(ke::group_file_lines(after, "polaris-kms").size(), ke::group_file_lines(start, "polaris-kms").size()) << "run " << run;
        if (run >= 1 && run <= 3) {
          // Plain --setup-host (settle, the move off the copy) and --disable-kms change nobody's groups.
          for (const auto &command : fake.commands) {
            EXPECT_FALSE(changes_groups(command)) << "run " << run << ": " << command;
          }
          EXPECT_EQ(after, start) << "run " << run;
          EXPECT_FALSE(fs::exists(fake.membership("streamer"))) << "run " << run;
        }
        if (run == 4) {
          EXPECT_EQ(after, start) << "login never got the group, so /etc/group is exactly as it was";
        }
      }
    }
  }
}

TEST(KmsEnableTests, WhenLoginStillLacksTheGroupTheLineGoesBackExactlyAsItWas) {
  // Two accounts on the line, NSS that names systemd, and a systemd that never reads the files: after
  // groupdel login gives neither the group. Leaving it so would take the group from both and stop
  // their services at the next login, so /etc/group and /etc/gshadow go back as they were read.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\nwheel:x:10:streamer\npolaris-kms:x:959:streamer,gamer\nstreamer:x:1000:\n");
  write(fake.gshadow(), "root:::\npolaris-kms:!::streamer,gamer\n");
  fake.write_active_drop_in();
  fake.userdb_reads_membership = false;
  const auto group_before = read(fake.etc_group());
  const auto gshadow_before = read(fake.gshadow());
  const auto drop_in_before = read(fake.active());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_EQ(read(fake.etc_group()), group_before) << "the exact line, back where it was";
  EXPECT_EQ(read(fake.gshadow()), gshadow_before);
  EXPECT_TRUE(fake.host().in_group(fake.account)) << "the accounts keep the group";
  EXPECT_TRUE(fs::exists(fake.membership("streamer"))) << "the files stay, harmless";
  EXPECT_TRUE(fs::exists(fake.membership("gamer")));
  EXPECT_EQ(read(fake.active()), drop_in_before) << "capture keeps working as it did";
  EXPECT_FALSE(fs::exists(fake.etc_group().string() + ".polaris-restore"));
  const auto backup = fake.root / "etc/group.before-polaris";
  const auto gshadow_backup = fake.root / "etc/gshadow.before-polaris";
  EXPECT_EQ(read(backup), group_before) << "the copy stays too";
  ASSERT_EQ(fake.commands.size(), 7u);
  EXPECT_EQ(fake.commands[0], "cp -a \"" + fake.etc_group().string() + "\" \"" + backup.string() + "\"");
  EXPECT_EQ(fake.commands[1], "cp -a \"" + fake.gshadow().string() + "\" \"" + gshadow_backup.string() + "\"");
  EXPECT_EQ(fake.commands[2], R"(groupdel "polaris-kms")");
  EXPECT_EQ(fake.commands[3], "cp -a \"" + backup.string() + "\" \"" + fake.etc_group().string() + ".polaris-restore\"");
  EXPECT_EQ(fake.commands[4], "mv -f \"" + fake.etc_group().string() + ".polaris-restore\" \"" + fake.etc_group().string() + "\"");
  EXPECT_EQ(fake.commands[5], "cp -a \"" + gshadow_backup.string() + "\" \"" + fake.gshadow().string() + ".polaris-restore\"");
  EXPECT_EQ(fake.commands[6], "mv -f \"" + fake.gshadow().string() + ".polaris-restore\" \"" + fake.gshadow().string() + "\"");
  EXPECT_NE(outcome.refusal.find("login then did not give streamer and gamer the group"), std::string::npos) << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("is back exactly as it was"), std::string::npos) << outcome.refusal;
  EXPECT_NE(outcome.refusal.find("every account the line names keeps the group and DRM/KMS capture\nkeeps working"), std::string::npos) << outcome.refusal;
  EXPECT_EQ(outcome.refusal.find("systemd 249"), std::string::npos) << "nothing here shows the version";

  // If putting it back fails as well, the refusal gives the lines that do it.
  fake_host_t stuck;
  stuck.install_helper();
  stuck.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  stuck.userdb_reads_membership = false;
  stuck.failing.push_back("mv -f");
  const auto refused = ke::enable(stuck.account, stuck.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  EXPECT_NE(refused.refusal.find("  sudo cp -a " + (stuck.root / "etc/group.before-polaris").string() + " " + stuck.etc_group().string() + "\n"), std::string::npos)
    << refused.refusal;
}

TEST(KmsEnableTests, ANameOnTheLineThatCannotHaveAFileIsRefusedBeforeAnythingChanges) {
  for (const auto *name : {"1000", "../x"}) {
    fake_host_t fake;
    fake.install_helper();
    fake.layer_on_rpm_ostree(std::string {"root:x:0:\npolaris-kms:x:959:streamer,"} + name + "\n");
    const auto before = read(fake.etc_group());

    const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

    EXPECT_EQ(outcome.result, ke::result_e::failed) << name;
    EXPECT_TRUE(fake.commands.empty()) << name << ": no copy, no groupdel";
    EXPECT_EQ(read(fake.etc_group()), before) << name;
    EXPECT_FALSE(fs::exists(fake.userdb())) << name;
    EXPECT_FALSE(fs::exists(fake.root / "etc/group.before-polaris")) << name;
    EXPECT_FALSE(fs::exists(fake.active())) << name;
    EXPECT_NE(outcome.refusal.find(std::string {"The line names "} + name + ", which cannot be the name of a membership file"), std::string::npos)
      << outcome.refusal;
    EXPECT_NE(outcome.refusal.find(" and DRM/KMS capture were left as they were."), std::string::npos) << outcome.refusal;
    EXPECT_EQ(outcome.refusal.find("systemd 249"), std::string::npos);
  }
}

TEST(KmsEnableTests, WhatGroupdelWouldRefuseIsRefusedBeforeAnythingChanges) {
  // groupdel will not remove a group named on two lines, or one that is an account's primary group.
  fake_host_t twice;
  twice.install_helper();
  twice.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\npolaris-kms:x:959:\n");
  const auto twice_before = read(twice.etc_group());
  const auto doubled = ke::enable(twice.account, twice.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(doubled.result, ke::result_e::failed);
  EXPECT_TRUE(twice.commands.empty());
  EXPECT_EQ(read(twice.etc_group()), twice_before);
  EXPECT_FALSE(fs::exists(twice.userdb()));
  EXPECT_NE(doubled.refusal.find("has 2 lines for the polaris-kms group, and groupdel refuses a group named more than\nonce."), std::string::npos)
    << doubled.refusal;

  fake_host_t primary;
  primary.install_helper();
  primary.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  primary.primary = std::pair {959u, std::string {"gamer"}};
  const auto primary_before = read(primary.etc_group());
  const auto refused = ke::enable(primary.account, primary.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  EXPECT_TRUE(primary.commands.empty());
  EXPECT_EQ(read(primary.etc_group()), primary_before);
  EXPECT_FALSE(fs::exists(primary.userdb()));
  EXPECT_NE(refused.refusal.find("It is the primary group of gamer, and groupdel refuses"), std::string::npos) << refused.refusal;

  // Another group id is no obstacle.
  fake_host_t other;
  other.install_helper();
  other.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  other.primary = std::pair {958u, std::string {"gamer"}};
  EXPECT_EQ(ke::enable(other.account, other.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on);
  EXPECT_TRUE(other.kms_lines().empty());
}

TEST(KmsEnableTests, NamesOnTheLineThatAreNotMembersAreLeftOutNotKept) {
  // A name with no account, and root and nobody, whose groups nss-systemd never extends: none of them
  // gets a file, none is asked for afterwards, and the line still goes.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer,olduser,root,nobody\n");
  fake.no_account = {"olduser"};

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fake.kms_lines().empty());
  EXPECT_TRUE(fs::exists(fake.membership("streamer")));
  for (const auto *name : {"olduser", "root", "nobody"}) {
    EXPECT_FALSE(fs::exists(fake.membership(name))) << name;
  }
  EXPECT_NE(outcome.summary.find("Left out, with no membership file: olduser (there is no such account), root (root owns the helper and "
                                 "needs no membership) and nobody (systemd never gives nobody groups).\n"),
            std::string::npos)
    << outcome.summary;

  // When login still lacks the group, only the members to keep are named, and the line comes back.
  fake_host_t stuck;
  stuck.install_helper();
  stuck.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer,olduser\n");
  stuck.no_account = {"olduser"};
  stuck.userdb_reads_membership = false;
  const auto before = read(stuck.etc_group());
  const auto refused = ke::enable(stuck.account, stuck.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  EXPECT_EQ(read(stuck.etc_group()), before);
  EXPECT_NE(refused.refusal.find("login then did not give streamer the group"), std::string::npos) << refused.refusal;
  EXPECT_EQ(refused.refusal.find("olduser"), std::string::npos) << refused.refusal;

  // --disable-kms names only the accounts that would lose something.
  fake_host_t disabling;
  write(disabling.exe(), "packaged");
  disabling.install_helper();
  disabling.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer,olduser,root\n");
  disabling.no_account = {"olduser"};
  disabling.write_active_drop_in();
  const auto off = ke::disable(&disabling.account, disabling.host(), disabling.exe());
  EXPECT_EQ(off.result, ke::result_e::off) << off.refusal;
  EXPECT_EQ(off.summary.find("also takes the group"), std::string::npos) << off.summary;
  EXPECT_NE(off.summary.find("alone. Take the line out, keeping a copy:\n"), std::string::npos) << off.summary;
}

TEST(KmsEnableTests, AGroupdelThatFailsAfterTheLineWentGoesByWhatIsThere) {
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  fake.groupdel_fails_after_removing = true;

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_TRUE(fake.kms_lines().empty());
  EXPECT_NE(outcome.summary.find("groupdel reported an error, but the line is gone from " + fake.etc_group().string()), std::string::npos)
    << outcome.summary;

  // And when login then lacks the group, it is put back as for any other failed check.
  fake_host_t stuck;
  stuck.install_helper();
  stuck.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  stuck.groupdel_fails_after_removing = true;
  stuck.userdb_reads_membership = false;
  const auto before = read(stuck.etc_group());
  const auto refused = ke::enable(stuck.account, stuck.host(), "sudo -H polaris --setup-host --enable-kms");
  EXPECT_EQ(refused.result, ke::result_e::failed);
  EXPECT_EQ(read(stuck.etc_group()), before);
  EXPECT_NE(refused.refusal.find("is back exactly as it was"), std::string::npos) << refused.refusal;
}

TEST(KmsEnableTests, NsswitchThatWouldNotReachSystemdIsRefusedBeforeAnythingChanges) {
  // An initgroups line stops at files for an account in wheel; no altfiles leaves the group
  // unresolved once the line is gone. Both are known before anything changes.
  const std::vector<std::pair<std::string, std::string>> shapes {
    {"group:      files altfiles systemd\ninitgroups: files systemd\n", "  initgroups: files systemd\n"},
    {"group:      files systemd\n", "does not name altfiles"},
    {"group:      files [NOTFOUND=return] altfiles systemd\n", "  group:      files [NOTFOUND=return] altfiles systemd\n"},
  };
  for (const auto &[conf, named] : shapes) {
    for (const auto *start : {"root:x:0:\npolaris-kms:x:959:streamer\n", "root:x:0:\nwheel:x:10:streamer\n"}) {
      fake_host_t fake;
      fake.install_helper();
      fake.layer_on_rpm_ostree(start);
      fake.nsswitch_conf = conf;

      const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

      EXPECT_EQ(outcome.result, ke::result_e::failed) << conf;
      EXPECT_TRUE(fake.commands.empty()) << conf;
      EXPECT_EQ(read(fake.etc_group()), start) << conf;
      EXPECT_FALSE(fs::exists(fake.userdb())) << conf;
      EXPECT_FALSE(fs::exists(fake.active())) << conf;
      EXPECT_NE(outcome.refusal.find(named), std::string::npos) << "the refusal names the line that decided\n" << outcome.refusal;
    }
  }
}

TEST(KmsEnableTests, PlainSetupHostNeverWritesAMembershipFileOrRunsGroupdel) {
  // The move off the old recipe's copy is a plain run too: on an rpm-ostree host it changes nobody's
  // groups, keeps the copy that captures today, and says what --enable-kms would do.
  fake_host_t fresh;
  fresh.install_helper();
  fresh.follow_the_old_recipe();
  fresh.layer_on_rpm_ostree();
  const auto moved = ke::move_off_runtime_copy(fresh.account, fresh.host(), fresh.exe(), false);
  ASSERT_EQ(moved.result, ke::result_e::parked) << moved.refusal;
  EXPECT_TRUE(fresh.commands.empty());
  EXPECT_FALSE(fs::exists(fresh.userdb()));
  EXPECT_TRUE(fs::exists(fresh.copy())) << "the copy is what captures until the account joins";
  EXPECT_FALSE(fs::exists(fresh.active()));
  EXPECT_NE(moved.summary.find("streamer is not in the polaris-kms group"), std::string::npos) << moved.summary;
  EXPECT_NE(moved.summary.find("  sudo -H polaris --setup-host --enable-kms\n"), std::string::npos) << moved.summary;

  fake_host_t with_line;
  with_line.install_helper();
  with_line.follow_the_old_recipe();
  with_line.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  const auto before = read(with_line.etc_group());
  const auto kept = ke::move_off_runtime_copy(with_line.account, with_line.host(), with_line.exe(), false);
  EXPECT_EQ(kept.result, ke::result_e::on) << kept.refusal;
  EXPECT_EQ(read(with_line.etc_group()), before);
  EXPECT_FALSE(fs::exists(with_line.userdb()));
  EXPECT_FALSE(with_line.ran("cp -a"));
  EXPECT_FALSE(with_line.ran("groupdel"));
  EXPECT_NE(kept.summary.find("Take it out with\n  sudo -H polaris --setup-host --enable-kms\n"), std::string::npos) << kept.summary;
}

TEST(KmsEnableTests, DisableKmsNamesTheOtherAccountsAndKeepsEveryCopy) {
  fake_host_t fake;
  write(fake.exe(), "packaged");
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer,gamer,1000\n");
  fake.write_active_drop_in();
  write(fake.root / "etc/group.before-polaris", "the copy an earlier --enable-kms kept\n");

  const auto outcome = ke::disable(&fake.account, fake.host(), fake.exe());

  EXPECT_EQ(outcome.result, ke::result_e::off) << outcome.refusal;
  EXPECT_TRUE(fake.commands.empty());
  EXPECT_NE(outcome.summary.find("Taking the line out also takes the group from gamer and 1000."), std::string::npos) << outcome.summary;
  EXPECT_NE(outcome.summary.find("(1000 cannot have one):\n"
                                 "  sudo install -m 0644 -o root -g root /dev/null \"" +
                                 fake.membership("gamer").string() + "\"\n"),
            std::string::npos)
    << outcome.summary;
  EXPECT_EQ(outcome.summary.find(fake.membership("streamer").string() + "\"\n"), std::string::npos) << "the account turning capture off is meant to lose it";
  EXPECT_NE(outcome.summary.find("  sudo cp -a " + fake.etc_group().string() + " " + fake.etc_group().string() + ".before-polaris.1\n"), std::string::npos)
    << "never over the copy --enable-kms kept\n"
    << outcome.summary;
  EXPECT_EQ(read(fake.root / "etc/group.before-polaris"), "the copy an earlier --enable-kms kept\n");
}

TEST(KmsEnableTests, AMemberThroughTheLineAndAFileKeepsTheFileAsItIs) {
  // --enable-kms from 1.5.0 run again after the way out by hand: both the line and the file.
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  write(fake.membership("streamer"), "");

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  ASSERT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
  EXPECT_EQ(read(fake.membership("streamer")), "") << "left exactly as it is";
  EXPECT_TRUE(fake.kms_lines().empty());
  EXPECT_TRUE(fake.ran(R"(groupdel "polaris-kms")"));
  EXPECT_NE(outcome.summary.find(fake.membership("streamer").string() + ", which was there already."), std::string::npos) << outcome.summary;
}

TEST(KmsEnableTests, AFailedMembershipWriteStopsBeforeGroupdel) {
  fake_host_t fake;
  fake.install_helper();
  fake.layer_on_rpm_ostree("root:x:0:\npolaris-kms:x:959:streamer\n");
  write(fake.userdb(), "a file where the directory should be\n");
  const auto before = read(fake.etc_group());

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  ASSERT_EQ(fake.commands.size(), 1u) << "the copy, and nothing after it";
  EXPECT_TRUE(fake.commands[0].starts_with("cp -a "));
  EXPECT_EQ(read(fake.etc_group()), before);
  EXPECT_NE(outcome.refusal.find("That line is still there, and the copy is at " + (fake.root / "etc/group.before-polaris").string()), std::string::npos)
    << outcome.refusal;
}

TEST(KmsEnableTests, OrdinaryHostsNeverTouchUserdbOrRunGroupdel) {
  // Fedora Workstation, Arch, Ubuntu, SteamOS: enable, a plain run and disable as in 1.5.0.
  fake_host_t fake;
  fake.install_helper();
  write(fake.exe(), "packaged");
  fake.member = false;
  write(fake.etc_group(), "root:x:0:\npolaris-kms:x:957:\n");
  const auto before = read(fake.etc_group());

  ASSERT_EQ(ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on);
  EXPECT_EQ(ke::settle(fake.account, fake.host()).result, ke::result_e::unchanged);
  EXPECT_EQ(ke::disable(&fake.account, fake.host(), fake.exe()).result, ke::result_e::off);
  ASSERT_EQ(fake.commands.size(), 1u);
  EXPECT_EQ(fake.commands[0], R"(usermod -aG "polaris-kms" "streamer")");
  EXPECT_EQ(read(fake.etc_group()), before) << "the fake's usermod writes nothing; nothing else does either";
  EXPECT_FALSE(fs::exists(fake.userdb()));
  EXPECT_FALSE(fake.ran("cp -a"));
  EXPECT_FALSE(fake.ran("groupdel"));
}

TEST(KmsEnableTests, AFailedUsermodLeavesCaptureAsItWas) {
  fake_host_t fake;
  fake.install_helper();
  fake.member = false;
  fake.failing.push_back("usermod");

  const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");

  EXPECT_EQ(outcome.result, ke::result_e::failed);
  EXPECT_EQ(outcome.refusal, "Could not add streamer to the polaris-kms group, so DRM/KMS capture was left as it was.\n");
  EXPECT_TRUE(outcome.summary.empty());
  EXPECT_FALSE(fs::exists(ke::drop_in_dir(fake.account)));
  EXPECT_FALSE(fs::exists(fake.userdb()));
}

TEST(KmsEnableTests, OnlyTheGroupsOwnNameInTheImageMakesItLayered) {
  // The decision every rpm-ostree path hangs on: /usr/lib/group defines polaris-kms by its whole name.
  fake_host_t fake;
  fake.rpm_ostree = true;
  write(fake.etc_group(), "root:x:0:\npolaris-kms:x:959:streamer\n");
  for (const auto *image : {"root:x:0:\npolaris-kms-extra:x:958:\n", "root:x:0:\nxpolaris-kms:x:958:\n", "root:x:0:\npolaris-kms\n"}) {
    write(fake.image_group(), image);
    EXPECT_FALSE(ke::image_group_state(fake.host()).layered) << image;
  }
  write(fake.image_group(), "root:x:0:\npolaris-kms:x:959:\n");
  const auto state = ke::image_group_state(fake.host());
  EXPECT_TRUE(state.layered);
  EXPECT_EQ(state.etc_lines, (std::vector<std::string> {"polaris-kms:x:959:streamer"}));
  fs::remove(fake.image_group());
  EXPECT_FALSE(ke::image_group_state(fake.host()).layered) << "unreadable: the ordinary path, as before";
}

TEST(KmsEnableTests, OnlyAnOstreeHostWhoseImageHoldsTheGroupJoinsThroughUserdb) {
  // Fedora Workstation, Arch, Ubuntu, SteamOS: the group is in /etc/group, and usermod joins it.
  fake_host_t ordinary;
  ordinary.install_helper();
  ordinary.member = false;
  write(ordinary.etc_group(), "root:x:0:\npolaris-kms:x:957:\n");
  write(ordinary.image_group(), "root:x:0:\npolaris-kms:x:957:\n");  // not ostree, so this file says nothing
  ASSERT_EQ(ke::enable(ordinary.account, ordinary.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on);
  EXPECT_TRUE(ordinary.ran(R"(usermod -aG "polaris-kms" "streamer")"));
  EXPECT_FALSE(fs::exists(ordinary.userdb()));
  EXPECT_FALSE(ke::image_group_state(ordinary.host()).layered);

  // An ostree host whose image does not hold the group keeps the ordinary way too.
  fake_host_t image_without;
  image_without.install_helper();
  image_without.member = false;
  image_without.rpm_ostree = true;
  write(image_without.image_group(), "root:x:0:\n");
  write(image_without.etc_group(), "root:x:0:\npolaris-kms:x:957:\n");
  ASSERT_EQ(ke::enable(image_without.account, image_without.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on);
  EXPECT_TRUE(image_without.ran("usermod"));
  EXPECT_FALSE(fs::exists(image_without.userdb()));
  EXPECT_FALSE(ke::read_facts({}, &image_without.account, image_without.host()).group_line);
}

TEST(KmsEnableTests, BothNsswitchShapesJoinThroughUserdbAlike) {
  // Fedora CoreOS merges member lists, so getgrnam() there shows a userdb member; Bazzite does not.
  // Membership comes from the account's group list, so both give the same answers and the same files.
  for (const std::string conf : {
         "passwd:     files altfiles systemd\ngroup:      files altfiles systemd\n",
         "passwd:     files altfiles systemd\ngroup:      files [SUCCESS=merge] altfiles [SUCCESS=merge] systemd\n",
       }) {
    fake_host_t fresh;
    fresh.install_helper();
    fresh.layer_on_rpm_ostree();
    fresh.nsswitch_conf = conf;
    const auto joined = ke::enable(fresh.account, fresh.host(), "sudo -H polaris --setup-host --enable-kms");
    ASSERT_EQ(joined.result, ke::result_e::on) << conf << joined.refusal;
    EXPECT_TRUE(fs::exists(fresh.membership("streamer"))) << conf;
    EXPECT_TRUE(fresh.commands.empty()) << conf;

    fake_host_t by_hand;
    by_hand.install_helper();
    by_hand.layer_on_rpm_ostree();
    by_hand.nsswitch_conf = conf;
    write(by_hand.membership("streamer"), "");
    write(by_hand.parked(), "[Service]\nExecStart=\nExecStart=" + by_hand.helper().string() + "\n");
    const auto settled = ke::settle(by_hand.account, by_hand.host());
    ASSERT_EQ(settled.result, ke::result_e::on) << conf << settled.refusal;
    EXPECT_EQ(settled.summary.find("is not in the polaris-kms group"), std::string::npos) << conf;
    ASSERT_EQ(ke::enable(by_hand.account, by_hand.host(), "sudo -H polaris --setup-host --enable-kms").result, ke::result_e::on) << conf;
    EXPECT_TRUE(by_hand.commands.empty()) << conf << ": nothing to add, nothing to take out";
  }
}

TEST(KmsEnableTests, NsswitchDecidesWhetherLoginReachesSystemd) {
  const auto ok = [](const std::string &conf) {
    return ke::userdb_nss_problem(conf).empty();
  };
  // What the images ship: Bazzite, Fedora CoreOS, and authselect's group-merging profile.
  EXPECT_TRUE(ok("passwd:     files altfiles systemd\ngroup:      files altfiles systemd\n")) << "Bazzite";
  EXPECT_TRUE(ok("group: files [SUCCESS=merge] altfiles [SUCCESS=merge] systemd\n")) << "Fedora CoreOS";
  EXPECT_TRUE(ok("group: files [SUCCESS=merge] altfiles [SUCCESS=merge] systemd [SUCCESS=merge]\n"));
  // On the group line glibc goes on after a service that found groups; only an explicit return stops it.
  EXPECT_TRUE(ok("group: files [ NOTFOUND=continue ] altfiles systemd\n"));
  EXPECT_FALSE(ok("group: files [NOTFOUND=return] altfiles systemd\n"));
  EXPECT_FALSE(ok("group: files [!SUCCESS=return] altfiles systemd\n")) << "every status but SUCCESS returns";
  // An initgroups line decides instead, and there a service that found groups ends the walk.
  const auto stops = ke::userdb_nss_problem(std::string {"group: files altfiles systemd\ninitgroups: files systemd\n"});
  EXPECT_NE(stops.find("it stops at files for any\naccount files already puts in a group, before systemd is asked:\n  initgroups: files systemd"), std::string::npos)
    << stops;
  EXPECT_TRUE(ok("group: files altfiles systemd\ninitgroups: files [SUCCESS=continue] systemd\n"));
  EXPECT_TRUE(ok("group: files altfiles systemd\ninitgroups: files [SUCCESS=merge] systemd\n"));
  EXPECT_FALSE(ok("group: files altfiles systemd\ninitgroups: files\n"));
  // systemd, named exactly, on the line that decides.
  const auto missing = ke::userdb_nss_problem(std::string {"passwd: files systemd\ngroup: files altfiles\n"});
  EXPECT_NE(missing.find("it does not name systemd:\n  group: files altfiles"), std::string::npos) << missing;
  EXPECT_FALSE(ok("group: files altfiles systemd-extra\n"));
  EXPECT_FALSE(ok("group: files altfiles [systemd=return]\n")) << "a bracket holds actions, and this one does not parse";
  // glibc reads the last line for a database, and a line starting with # names none.
  EXPECT_FALSE(ok("group: files altfiles systemd\ngroup: files altfiles\n"));
  EXPECT_TRUE(ok("group: files altfiles\ngroup: files altfiles systemd\n"));
  EXPECT_FALSE(ok("# group: files altfiles systemd\ngroup: files altfiles\n"));
  // A # later in a line is no comment to glibc: it reads as a service, and systemd after it still counts.
  EXPECT_TRUE(ok("group: files altfiles # systemd\n"));
  EXPECT_FALSE(ok("group: files altfiles #systemd\n")) << "one service, #systemd, which is not systemd";
  // glibc skips spaces on both sides of the = in a bracket.
  EXPECT_TRUE(ok("group: files [SUCCESS = merge] altfiles [ SUCCESS = merge ] systemd\n"));
  EXPECT_TRUE(ok("group: files altfiles systemd\ninitgroups: files [SUCCESS = continue] systemd\n"));
  EXPECT_FALSE(ok("group: files [NOTFOUND = return] altfiles systemd\n"));
  // The group lives in /usr/lib/group, which only altfiles reads.
  const auto no_altfiles = ke::userdb_nss_problem(std::string {"group: files systemd\n"});
  EXPECT_NE(no_altfiles.find("does not name altfiles"), std::string::npos) << no_altfiles;
  EXPECT_FALSE(ok("group: files [NOTFOUND=return] systemd altfiles\n"));
  // Without the file glibc reads files alone.
  EXPECT_FALSE(ke::userdb_nss_problem(std::nullopt).empty());
  EXPECT_FALSE(ok(""));
}

TEST(KmsEnableTests, GroupLinesAndMembershipNamesAreReadExactly) {
  const std::string text = "root:x:0:\npolaris-kms-extra:x:958:a\nxpolaris-kms:x:960:b\npolaris-kms:x:959:streamer, gamer\npolaris-kms:x:977:";
  const auto lines = ke::group_file_lines(text, "polaris-kms");
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0], "polaris-kms:x:959:streamer, gamer");
  EXPECT_EQ(lines[1], "polaris-kms:x:977:");
  EXPECT_EQ(ke::group_line_members(lines[0]), (std::vector<std::string> {"streamer", "gamer"}));
  EXPECT_TRUE(ke::group_line_members(lines[1]).empty());
  EXPECT_TRUE(ke::group_line_members("broken").empty());

  EXPECT_TRUE(ke::membership_name_ok("streamer"));
  EXPECT_TRUE(ke::membership_name_ok("first.last"));
  EXPECT_TRUE(ke::membership_name_ok("tester150"));
  for (const auto *bad : {"", ".", "..", "a/b", "a:b", "a b", "-rf", "1000", "tab\there"}) {
    EXPECT_FALSE(ke::membership_name_ok(bad)) << bad;
  }
}

TEST(KmsEnableTests, MembershipIsAskedThroughTheAccountsGroupList) {
  // The real lookup, on whatever account runs the tests: its own primary group counts, a group
  // that does not exist does not, and neither does an account that does not exist.
  if (const auto *pw = getpwuid(geteuid())) {
    const std::string name = pw->pw_name;
    const gid_t primary = pw->pw_gid;
    if (const auto *gr = getgrgid(primary)) {
      EXPECT_TRUE(ke::user_in_group(name, std::string {gr->gr_name}.c_str()));
    }
    EXPECT_FALSE(ke::user_in_group(name, "polaris-no-such-group-728"));

    // Past the primary group the answer is the walk over getgrouplist's list: every group it lists
    // counts, and a group that exists but is not on it does not.
    std::vector<gid_t> listed(256);
    int count = static_cast<int>(listed.size());
    ASSERT_GE(getgrouplist(name.c_str(), primary, listed.data(), &count), 0);
    listed.resize(static_cast<std::size_t>(count));
    std::vector<std::string> in_list;
    std::vector<std::string> not_in_list;
    setgrent();
    while (const auto *gr = getgrent()) {
      const bool on = std::find(listed.begin(), listed.end(), gr->gr_gid) != listed.end();
      if (gr->gr_gid != primary) {
        (on ? in_list : not_in_list).emplace_back(gr->gr_name);
      }
    }
    endgrent();
    for (const auto &group : in_list) {
      if (const auto *gr = getgrnam(group.c_str()); gr && std::find(listed.begin(), listed.end(), gr->gr_gid) != listed.end()) {
        EXPECT_TRUE(ke::user_in_group(name, group.c_str())) << group;
      }
    }
    ASSERT_FALSE(not_in_list.empty()) << "every host has a group its test account is not in";
    for (const auto &group : not_in_list) {
      if (const auto *gr = getgrnam(group.c_str()); gr && gr->gr_gid != primary && std::find(listed.begin(), listed.end(), gr->gr_gid) == listed.end()) {
        EXPECT_FALSE(ke::user_in_group(name, group.c_str())) << group;
      }
    }
  }
  EXPECT_FALSE(ke::user_in_group("polaris-no-such-account-728", "root"));

  // getgrouplist is what login asks; a group's member list misses a membership systemd's userdb gives.
  const auto header = read(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/kms_enable.h");
  const auto body_start = header.find("inline bool user_in_group(");
  ASSERT_NE(body_start, std::string::npos);
  const auto body = header.substr(body_start, header.find("\n  }\n", body_start) - body_start);
  EXPECT_NE(body.find("getgrouplist("), std::string::npos);
  EXPECT_EQ(body.find("gr_mem"), std::string::npos);

  const auto source = read(fs::path {POLARIS_SOURCE_DIR} / "src/entry_handler.cpp");
  EXPECT_NE(source.find("return platf::kms_enable::user_in_group(account.name, std::string {platf::user_unit::kms_group}.c_str());"), std::string::npos);
  EXPECT_NE(source.find("return platf::input_access::host_is_ostree_booted();"), std::string::npos);
  EXPECT_NE(source.find("return platf::kms_enable::read_small_file(\"/etc/nsswitch.conf\");"), std::string::npos);
  EXPECT_NE(source.find("return ::chown(path.c_str(), 0, 0) == 0;"), std::string::npos);
  EXPECT_EQ(source.find("group_only_in_image"), std::string::npos) << "nothing copies the group into /etc/group any more";
}

TEST(KmsEnableTests, TurningKmsOnSaysWhenKWinWithholdsHostVirtualDisplay) {
  // A KDE host that ran --enable-kms got no Host Virtual Display until it was undone (#519).
  const auto summary_for = [](std::optional<std::string> capture) {
    fake_host_t fake;
    fake.install_helper();
    fake.capture = std::move(capture);
    const auto outcome = ke::enable(fake.account, fake.host(), "sudo -H polaris --setup-host --enable-kms");
    EXPECT_EQ(outcome.result, ke::result_e::on) << outcome.refusal;
    return outcome.summary;
  };
  const std::string note = "KWin withholds its screencast\nprotocol from a program that holds this capability.";
  const std::string remedy = "when linux_virtual_display_backend = kwin and capture is Autodetect or portal; with capture = kms\nit keeps it";

  for (const auto &capture : std::vector<std::optional<std::string>> {std::string {"kms"}, std::string {"auto"}, std::nullopt}) {
    const auto summary = summary_for(capture);
    EXPECT_NE(summary.find(note), std::string::npos) << summary;
    EXPECT_NE(summary.find(remedy), std::string::npos) << summary;
  }
  // Capture through the portal or KWin already gives the capability up, and the summary says so.
  for (const auto *capture : {"portal", "kwin"}) {
    EXPECT_EQ(summary_for(std::string {capture}).find(note), std::string::npos) << capture;
  }

  // Parked until the next login, the account still gets the note.
  fake_host_t parked;
  parked.install_helper();
  parked.member = false;
  parked.session = ke::session_group_e::not_live;
  const auto outcome = ke::enable(parked.account, parked.host(), "sudo -H polaris --setup-host --enable-kms");
  ASSERT_EQ(outcome.result, ke::result_e::parked) << outcome.refusal;
  EXPECT_NE(outcome.summary.find(note), std::string::npos) << outcome.summary;
}

#endif
