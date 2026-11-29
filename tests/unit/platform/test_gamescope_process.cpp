/**
 * @file tests/unit/platform/test_gamescope_process.cpp
 * @brief Behavioral tests for Polaris gamescope ownership and XWayland routing.
 */
#include "../../tests_common.h"

#if !defined(_WIN32)
  #include "src/platform/linux/gamescope_process.h"

  #include <algorithm>
  #include <chrono>
  #include <cstring>
  #include <filesystem>
  #include <fstream>
  #include <string>
  #include <vector>

  #include <cstdio>

  #include <fcntl.h>
  #include <sys/file.h>
  #include <sys/socket.h>
  #include <sys/stat.h>
  #include <sys/sysmacros.h>
  #include <sys/un.h>
  #include <unistd.h>

namespace {
  namespace fs = std::filesystem;
  namespace gp = stream_runtime::gamescope_process;

  class fake_proc_tree_t {
  public:
    fake_proc_tree_t() {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      root = fs::temp_directory_path() / ("polaris-gamescope-process-" + std::to_string(nonce));
      proc = root / "proc";
      runtime = root / "run";
      x11 = root / "tmp" / ".X11-unix";
      fs::create_directories(proc / "net");
      fs::create_directories(runtime);
      fs::create_directories(x11);
      // The kernel's lock table always exists; a test adds the rows it needs.
      std::ofstream(proc / "locks");
    }

    /// A row of the kernel's lock table: `pid` holds a lock on `inode` of `path`'s filesystem.
    void add_held_lock(long pid, std::uint64_t inode, const fs::path &on_filesystem_of) {
      struct stat where {};
      ASSERT_EQ(stat(on_filesystem_of.c_str(), &where), 0);
      char location[64];
      std::snprintf(location, sizeof(location), "%02x:%02x:%llu", major(where.st_dev), minor(where.st_dev),
                    static_cast<unsigned long long>(inode));
      std::ofstream(proc / "locks", std::ios::app)
        << ++lock_rows << ": FLOCK  ADVISORY  WRITE " << pid << ' ' << location << " 0 EOF\n";
    }

    ~fake_proc_tree_t() {
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    void add_process(
      int pid,
      int ppid,
      std::uint64_t start_time,
      const std::vector<std::string> &argv,
      const std::vector<std::uint64_t> &socket_inodes = {},
      const fs::path &executable_override = {},
      int pgid = -1,
      int session = -1,
      const std::vector<std::pair<std::string, std::string>> &environment = {}
    ) {
      const auto dir = proc / std::to_string(pid);
      fs::remove_all(dir);
      fs::create_directories(dir / "fd");
      const auto executable = !executable_override.empty() ? executable_override :
                              argv.empty() ? fs::path {"/usr/bin/process"} : fs::path {argv.front()};
      fs::create_symlink(executable, dir / "exe");

      // gamescope_process rejects pgid/session <= 1 (init / kthreadd). Default to a
      // setsid()-style identity so ownership validation matches real gamescope.
      if (pgid <= 1) {
        pgid = pid;
      }
      if (session <= 1) {
        session = pid;
      }

      std::ofstream stat(dir / "stat");
      stat << pid << " (" << (argv.empty() ? "process" : fs::path(argv.front()).filename().string())
           << ") S " << ppid << ' ' << pgid << ' ' << session;
      // Fields 7..21 are irrelevant here; starttime is field 22.
      for (int field = 7; field <= 21; ++field) {
        stat << " 0";
      }
      stat << ' ' << start_time << '\n';

      std::ofstream cmdline(dir / "cmdline", std::ios::binary);
      for (const auto &arg : argv) {
        cmdline.write(arg.data(), static_cast<std::streamsize>(arg.size()));
        cmdline.put('\0');
      }

      if (!environment.empty()) {
        std::ofstream environ_file(dir / "environ", std::ios::binary);
        for (const auto &[key, value] : environment) {
          const auto entry = key + "=" + value;
          environ_file.write(entry.data(), static_cast<std::streamsize>(entry.size()));
          environ_file.put('\0');
        }
      }

      int fd = 3;
      for (const auto inode : socket_inodes) {
        fs::create_symlink("socket:[" + std::to_string(inode) + "]", dir / "fd" / std::to_string(fd++));
      }
    }

    void add_unix_socket(std::uint64_t inode, const fs::path &path) {
      std::ofstream(path).put('\n');
      unix_rows += "0000000000000000: 00000002 00000000 00010000 0001 01 " +
                   std::to_string(inode) + " " + path.string() + "\n";
    }

    // Kernel shapes on the listener's path: connected (flags 00000000, state 03),
    // queued (00000000, 02, inode 0), bound but not listening (00000000, 01).
    void add_unix_row(const std::string &flags, const std::string &state, std::uint64_t inode, const std::string &path) {
      unix_rows += "0000000000000000: 00000003 00000000 " + flags + " 0001 " + state + " " +
                   std::to_string(inode) + " " + path + "\n";
    }

    void set_cgroup(int pid, const std::string &cgroup) const {
      std::ofstream(proc / std::to_string(pid) / "cgroup") << cgroup << '\n';
    }

    void flush_unix_sockets() const {
      std::ofstream(proc / "net" / "unix")
        << "Num RefCount Protocol Flags Type St Inode Path\n"
        << unix_rows;
    }

    void replace_unix_socket(std::uint64_t inode, const fs::path &path) {
      unix_rows.clear();
      add_unix_socket(inode, path);
      flush_unix_sockets();
    }

    fs::path root;
    fs::path proc;
    fs::path runtime;
    fs::path x11;
    std::string unix_rows;
    int lock_rows = 0;
  };

  gp::lookup_paths_t paths_for(const fake_proc_tree_t &tree) {
    return {
      .proc_root = tree.proc,
      .proc_net_unix = tree.proc / "net" / "unix",
      .x11_socket_dir = tree.x11,
    };
  }

  // gamescope 410 can hold gamescope-0 as 500 and the server end of a
  // connection as 510; its Xwayland 411 can hold X4 as 604 and a connection as
  // 614. Each test supplies the /proc/net/unix rows.
  struct owned_socket_tree_t {
    fake_proc_tree_t tree;
    fs::path gamescope_socket = tree.runtime / "gamescope-0";
    fs::path x4 = tree.x11 / "X4";
    gp::marker_t marker {
      .pid = 410, .start_time = 9001, .role = "runtime", .executable = "/usr/bin/gamescope"
    };

    owned_socket_tree_t() {
      std::ofstream(gamescope_socket).put('\n');
      std::ofstream(x4).put('\n');
      tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend=headless"}, {500, 510});
      tree.add_process(411, 410, 9002, {"/usr/bin/Xwayland", ":4"}, {604, 614});
    }

    bool owns_gamescope_socket() const {
      return gp::process_tree_owns_socket(marker, gamescope_socket, paths_for(tree));
    }

    std::optional<std::string> x11_display() const {
      return gp::discover_owned_x11_display(marker, paths_for(tree));
    }
  };
}  // namespace

TEST(GamescopeProcessOwnershipTests, MarkerRequiresExactGenerationRoleAndHeadlessGamescopeIdentity) {
  fake_proc_tree_t tree;
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend", "headless", "--", "sleep", "infinity"});
  const auto marker_path = tree.runtime / "polaris-gamescope.pid";

  ASSERT_TRUE(gp::write_marker(marker_path, {
    .pid = 410, .start_time = 9001, .role = "idle", .executable = "/usr/bin/gamescope"
  }));
  EXPECT_TRUE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());
  EXPECT_FALSE(gp::validated_marker(marker_path, "nested", paths_for(tree)).has_value());

  ASSERT_TRUE(gp::write_marker(marker_path, {
    .pid = 410, .start_time = 9000, .role = "idle", .executable = "/usr/bin/gamescope"
  }));
  EXPECT_FALSE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());

  tree.add_process(410, 1, 9001, {"/usr/bin/unrelated-compositor", "--backend", "headless"});
  ASSERT_TRUE(gp::write_marker(marker_path, {
    .pid = 410, .start_time = 9001, .role = "idle", .executable = "/usr/bin/gamescope"
  }));
  EXPECT_FALSE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());

  // argv[0] alone is forgeable; /proc/<pid>/exe must also resolve to gamescope.
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend", "headless"});
  fs::remove(tree.proc / "410" / "exe");
  fs::create_symlink("/usr/bin/sleep", tree.proc / "410" / "exe");
  EXPECT_FALSE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());
}

TEST(GamescopeProcessOwnershipTests, PinsRenamedSelectedBuildAndRejectsOtherExecutableWithSameArgv) {
  fake_proc_tree_t tree;
  const fs::path selected = "/private/bin/polaris-gamescope";
  auto paths = paths_for(tree);
  paths.selected_gamescope = selected;
  tree.add_process(420, 1, 9200, {selected.string(), "--backend=headless", "--", "game", "--hdr-enabled"});
  const auto owner = gp::marker_for_pid(420, "runtime", paths);
  ASSERT_TRUE(owner);
  const auto file = tree.runtime / "polaris-gamescope.pid";
  ASSERT_TRUE(gp::write_marker(file, *owner, paths));
  EXPECT_EQ(gp::validated_marker(file, "runtime", paths), owner);
  EXPECT_FALSE(gp::process_has_argument(*owner, "--hdr-enabled", paths));
  tree.add_process(420, 1, 9200, {selected.string(), "--backend=headless"}, {}, "/other/bin/polaris-gamescope");
  EXPECT_FALSE(gp::marker_for_pid(420, "runtime", paths));
  EXPECT_FALSE(gp::validated_marker(file, "runtime", paths));
  tree.add_process(420, 1, 9200, {selected.string(), "--", "game", "--backend=headless"});
  EXPECT_FALSE(gp::marker_for_pid(420, "runtime", paths));
}

TEST(GamescopeProcessOwnershipTests, AcceptsAndPinsNixWrappedGamescopeExecutable) {
  fake_proc_tree_t tree;
  const fs::path wrapper = "/nix/store/fake-gamescope/bin/gamescope";
  const fs::path wrapped = "/nix/store/fake-gamescope/bin/.gamescope-wrapped";
  tree.add_process(420, 1, 9200, {wrapper.string(), "--backend", "headless"}, {}, wrapped);

  const auto marker = gp::marker_for_pid(420, "idle", paths_for(tree));
  ASSERT_TRUE(marker.has_value());
  EXPECT_EQ(marker->executable, wrapped);

  const auto marker_path = tree.runtime / "polaris-gamescope.pid";
  ASSERT_TRUE(gp::write_marker(marker_path, *marker));
  EXPECT_TRUE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());

  fs::remove(tree.proc / "420" / "exe");
  fs::create_symlink("/nix/store/other-gamescope/bin/.gamescope-wrapped", tree.proc / "420" / "exe");
  EXPECT_FALSE(gp::validated_marker(marker_path, "idle", paths_for(tree)).has_value());
}

TEST(GamescopeProcessOwnershipTests, CapturesGenerationFromProcAndReadsExactArguments) {
  fake_proc_tree_t tree;
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend=headless", "--hdr-enabled"});

  const auto marker = gp::marker_for_pid(410, "runtime", paths_for(tree));
  ASSERT_TRUE(marker.has_value());
  EXPECT_EQ(*marker, (gp::marker_t {
    .pid = 410,
    .start_time = 9001,
    .role = "runtime",
    .executable = "/usr/bin/gamescope",
  }));
  EXPECT_TRUE(gp::process_has_argument(*marker, "--hdr-enabled", paths_for(tree)));
  EXPECT_FALSE(gp::process_has_argument(*marker, "--hdr-debug-force-output", paths_for(tree)));
}

TEST(GamescopeProcessOwnershipTests, SteamIntegrationMatchesOnlyTheMarkedCompositor) {
  fake_proc_tree_t tree;
  const auto paths = paths_for(tree);
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend", "headless", "--", "player", "--steam"});
  const auto without_steam = gp::marker_for_pid(410, "runtime", paths);
  ASSERT_TRUE(without_steam.has_value());
  EXPECT_TRUE(gp::process_matches_steam_integration(*without_steam, false, paths));
  EXPECT_FALSE(gp::process_matches_steam_integration(*without_steam, true, paths));

  tree.add_process(410, 1, 9002, {"/usr/bin/gamescope", "--backend", "headless", "--steam", "--", "sleep", "infinity"});
  const auto with_steam = gp::marker_for_pid(410, "runtime", paths);
  ASSERT_TRUE(with_steam.has_value());
  EXPECT_TRUE(gp::process_matches_steam_integration(*with_steam, true, paths));
  EXPECT_FALSE(gp::process_matches_steam_integration(*with_steam, false, paths));
  EXPECT_FALSE(gp::process_matches_steam_integration(*without_steam, false, paths));
  EXPECT_FALSE(gp::process_matches_steam_integration(*without_steam, true, paths));
}

TEST(GamescopeProcessOwnershipTests, PinsAbsoluteArgvWhenFileCapabilitiesHideProcExe) {
  fake_proc_tree_t tree;
  const auto executable = tree.root / "bin" / "gamescope";
  fs::create_directories(executable.parent_path());
  std::ofstream(executable).put('\n');
  fs::permissions(
    executable,
    fs::perms::owner_read | fs::perms::owner_exec |
      fs::perms::group_read | fs::perms::group_exec |
      fs::perms::others_read | fs::perms::others_exec
  );
  tree.add_process(410, 1, 9001, {executable.string(), "--backend", "headless"}, {}, executable);

  auto paths = paths_for(tree);
  paths.read_executable_for_tests = [](int, std::error_code &ec) -> std::optional<fs::path> {
    ec = std::make_error_code(std::errc::permission_denied);
    return std::nullopt;
  };
  const auto marker = gp::marker_for_pid(410, "runtime", paths);
  ASSERT_TRUE(marker.has_value());
  EXPECT_EQ(marker->executable, fs::canonical(executable));

  const auto marker_path = tree.runtime / "polaris-gamescope.pid";
  ASSERT_TRUE(gp::write_marker(marker_path, *marker));
  EXPECT_TRUE(gp::validated_marker(marker_path, "runtime", paths).has_value());

  // argv[0] is the fallback authority only when the launcher supplied an
  // absolute executable. A forgeable relative process title still fails.
  tree.add_process(410, 1, 9001, {"gamescope", "--backend", "headless"}, {}, executable);
  EXPECT_FALSE(gp::marker_for_pid(410, "runtime", paths).has_value());
}

TEST(GamescopeProcessOwnershipTests, UsesUnixPeerCredentialsWhenProcFdLinksAreHidden) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  tree.add_unix_socket(500, gamescope_socket);
  tree.flush_unix_sockets();
  fs::remove(gamescope_socket);

  const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  ASSERT_GE(listener, 0);
  sockaddr_un address {};
  address.sun_family = AF_UNIX;
  const auto socket_path = gamescope_socket.string();
  ASSERT_LT(socket_path.size(), sizeof(address.sun_path));
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  ASSERT_EQ(bind(listener, reinterpret_cast<const sockaddr *>(&address), sizeof(address)), 0);
  ASSERT_EQ(listen(listener, 4), 0);

  const int peer_pid = getpid();
  const int root_pid = peer_pid == 410 ? 411 : 410;
  tree.add_process(root_pid, 1, 9001, {"/usr/bin/gamescope", "--backend=headless"});
  tree.add_process(peer_pid, root_pid, 9002, {"/usr/bin/socket-server"});

  const gp::marker_t marker {
    .pid = root_pid, .start_time = 9001, .role = "runtime", .executable = "/usr/bin/gamescope"
  };
  EXPECT_TRUE(gp::process_tree_owns_socket(marker, gamescope_socket, paths_for(tree)));

  tree.add_process(peer_pid, 1, 9002, {"/usr/bin/socket-server"});
  EXPECT_FALSE(gp::process_tree_owns_socket(marker, gamescope_socket, paths_for(tree)));
  EXPECT_EQ(close(listener), 0);
}

TEST(GamescopeProcessOwnershipTests, SelectsOnlyXwaylandDescendedFromMarkedRuntimeAndPreservesHostXZero) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const auto host_x0 = tree.x11 / "X0";
  const auto stale_x2 = tree.x11 / "X2";
  const auto spoofed_x3 = tree.x11 / "X3";
  const auto owned_x4 = tree.x11 / "X4";

  tree.add_unix_socket(500, gamescope_socket);
  tree.add_unix_socket(600, host_x0);
  tree.add_unix_socket(602, stale_x2);
  tree.add_unix_socket(603, spoofed_x3);
  tree.add_unix_socket(604, owned_x4);
  tree.flush_unix_sockets();

  tree.add_process(410, 1, 9001,
                   {"/usr/bin/gamescope", "--backend", "headless", "--xwayland-count", "2"}, {500});
  tree.add_process(411, 410, 9002, {"/usr/bin/Xwayland", ":4"}, {604});
  tree.add_process(413, 1, 8000, {"/usr/bin/Xwayland", ":2"}, {602});
  tree.set_cgroup(410, "0::/user.slice/polaris.service");
  tree.set_cgroup(413, "0::/user.slice/polaris.service");
  tree.add_process(412, 410, 9003, {"/usr/bin/Xwayland", ":3"}, {603});
  fs::remove(tree.proc / "412" / "exe");
  fs::create_symlink("/usr/bin/sleep", tree.proc / "412" / "exe");
  tree.add_process(99, 1, 100, {"/usr/bin/Xorg", ":0"}, {600});

  const gp::marker_t marker {
    .pid = 410, .start_time = 9001, .role = "idle", .executable = "/usr/bin/gamescope"
  };
  EXPECT_TRUE(gp::process_tree_owns_socket(marker, gamescope_socket, paths_for(tree)));
  const auto original_unix_rows = tree.unix_rows;
  auto rebound_wayland_paths = paths_for(tree);
  rebound_wayland_paths.before_socket_ownership_return_for_tests = [&]() {
    tree.replace_unix_socket(501, gamescope_socket);
  };
  EXPECT_FALSE(gp::process_tree_owns_socket(marker, gamescope_socket, rebound_wayland_paths));
  tree.unix_rows = original_unix_rows;
  tree.flush_unix_sockets();
  EXPECT_EQ(gp::discover_owned_x11_display(marker, paths_for(tree)), std::optional<std::string>(":4"));
  auto rebound_paths = paths_for(tree);
  rebound_paths.before_x11_return_for_tests = [&]() { tree.replace_unix_socket(605, owned_x4); };
  EXPECT_FALSE(gp::discover_owned_x11_display(marker, rebound_paths));
  EXPECT_TRUE(fs::exists(host_x0));
}

TEST(GamescopeProcessOwnershipTests, FailsClosedWhenOnlyUnrelatedXwaylandExists) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const auto unrelated_x2 = tree.x11 / "X2";

  tree.add_unix_socket(500, gamescope_socket);
  tree.add_unix_socket(602, unrelated_x2);
  tree.flush_unix_sockets();

  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend=headless"}, {500});
  tree.add_process(777, 1, 300, {"Xwayland.bin", ":2"}, {602});

  const gp::marker_t marker {
    .pid = 410, .start_time = 9001, .role = "runtime", .executable = "/usr/bin/gamescope"
  };
  EXPECT_FALSE(gp::discover_owned_x11_display(marker, paths_for(tree)).has_value());
  EXPECT_TRUE(fs::exists(unrelated_x2));
}
TEST(GamescopeProcessOwnershipTests, FailsClosedOnDuplicateSocketPathRows) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  std::ofstream(gamescope_socket.string() + ".lock").put('\n');
  const auto x4 = tree.x11 / "X4";

  // /proc/net/unix may retain an unlinked old listener while a successor has
  // rebound the same pathname. Neither row is authoritative by pathname.
  tree.add_unix_socket(500, gamescope_socket);
  tree.add_unix_socket(501, gamescope_socket);
  tree.add_unix_socket(604, x4);
  tree.add_unix_socket(605, x4);
  tree.flush_unix_sockets();
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend=headless"}, {500});
  tree.add_process(411, 410, 9002, {"Xwayland", ":4"}, {604});

  const gp::marker_t marker {
    .pid = 410, .start_time = 9001, .role = "runtime", .executable = "/usr/bin/gamescope"
  };
  // Pathname is ambiguous → cannot claim exclusive ownership of gamescope-0.
  EXPECT_FALSE(gp::process_tree_owns_socket(marker, gamescope_socket, paths_for(tree)));
  // Duplicate X11 pathname rows are ambiguous after unlink/rebind; routing must
  // fail closed even when one stale inode is held by a related Xwayland.
  EXPECT_EQ(gp::discover_owned_x11_display(marker, paths_for(tree)), std::nullopt);
  // Ambiguous pathnames are not safe to reclaim.
  EXPECT_TRUE(gp::socket_has_live_holder(gamescope_socket, paths_for(tree)));
  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));
}

TEST(GamescopeProcessOwnershipTests, SelectsTheSingleListeningRow) {
  owned_socket_tree_t owned;
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.flush_unix_sockets();

  EXPECT_TRUE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::optional<std::string>(":4"));
}

TEST(GamescopeProcessOwnershipTests, PathnameConnectionsDoNotHideTheListener) {
  owned_socket_tree_t owned;
  // Wayland clients always connect by pathname, and so does an X client that
  // cannot reach the abstract socket. Each connection adds a row carrying the
  // listener's path: queued with inode 0 until accepted, then connected.
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_row("00000000", "03", 510, owned.gamescope_socket.string());
  owned.tree.add_unix_row("00000000", "03", 511, owned.gamescope_socket.string());
  owned.tree.add_unix_row("00000000", "02", 0, owned.gamescope_socket.string());
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.add_unix_row("00000000", "03", 614, owned.x4.string());
  owned.tree.add_unix_row("00000000", "03", 615, owned.x4.string());
  owned.tree.add_unix_row("00000000", "02", 0, owned.x4.string());
  owned.tree.flush_unix_sockets();

  EXPECT_TRUE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::optional<std::string>(":4"));
  // A connection still references the pathname, so it is never reclaimable.
  std::ofstream(owned.gamescope_socket.string() + ".lock").put('\n');
  EXPECT_TRUE(gp::socket_has_live_holder(owned.gamescope_socket, paths_for(owned.tree)));
  EXPECT_FALSE(gp::remove_orphan_socket(owned.gamescope_socket, paths_for(owned.tree)));
  EXPECT_TRUE(fs::exists(owned.gamescope_socket));
}

TEST(GamescopeProcessOwnershipTests, AConnectionBeforeTheFinalCheckKeepsTheListener) {
  owned_socket_tree_t owned;
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.flush_unix_sockets();
  auto paths = paths_for(owned.tree);
  paths.before_socket_ownership_return_for_tests = [&]() {
    owned.tree.add_unix_row("00000000", "03", 510, owned.gamescope_socket.string());
    owned.tree.flush_unix_sockets();
  };
  paths.before_x11_return_for_tests = [&]() {
    owned.tree.add_unix_row("00000000", "03", 614, owned.x4.string());
    owned.tree.flush_unix_sockets();
  };

  EXPECT_TRUE(gp::process_tree_owns_socket(owned.marker, owned.gamescope_socket, paths));
  EXPECT_EQ(gp::discover_owned_x11_display(owned.marker, paths), std::optional<std::string>(":4"));
}

TEST(GamescopeProcessOwnershipTests, ASecondListenerFailsClosedBesideConnections) {
  owned_socket_tree_t owned;
  // An unlinked listener and its rebound successor are both listening rows.
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_row("00000000", "03", 510, owned.gamescope_socket.string());
  owned.tree.add_unix_row("00010000", "01", 501, owned.gamescope_socket.string());
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.add_unix_row("00000000", "03", 614, owned.x4.string());
  owned.tree.add_unix_row("00010000", "01", 605, owned.x4.string());
  owned.tree.flush_unix_sockets();

  EXPECT_FALSE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::nullopt);
  EXPECT_TRUE(gp::socket_has_live_holder(owned.gamescope_socket, paths_for(owned.tree)));

  // A successor that binds before the final check is refused as well.
  owned.tree.unix_rows.clear();
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.flush_unix_sockets();
  auto paths = paths_for(owned.tree);
  paths.before_socket_ownership_return_for_tests = [&]() {
    owned.tree.add_unix_row("00010000", "01", 501, owned.gamescope_socket.string());
    owned.tree.flush_unix_sockets();
  };
  paths.before_x11_return_for_tests = [&]() {
    owned.tree.add_unix_row("00010000", "01", 605, owned.x4.string());
    owned.tree.flush_unix_sockets();
  };
  EXPECT_FALSE(gp::process_tree_owns_socket(owned.marker, owned.gamescope_socket, paths));
  EXPECT_EQ(gp::discover_owned_x11_display(owned.marker, paths), std::nullopt);
}

TEST(GamescopeProcessOwnershipTests, AbstractRowsNeverStandInForThePathname) {
  owned_socket_tree_t owned;
  // Xwayland also listens on the abstract name "@/tmp/.X11-unix/X<n>", where
  // most X clients connect. Its rows never carry the pathname.
  const auto abstract_gamescope = "@" + owned.gamescope_socket.string();
  const auto abstract_x4 = "@" + owned.x4.string();
  owned.tree.add_unix_row("00010000", "01", 520, abstract_gamescope);
  owned.tree.add_unix_row("00000000", "03", 521, abstract_gamescope);
  owned.tree.add_unix_row("00010000", "01", 624, abstract_x4);
  owned.tree.add_unix_row("00000000", "03", 625, abstract_x4);
  owned.tree.add_unix_row("00000000", "03", 626, abstract_x4);
  owned.tree.flush_unix_sockets();

  EXPECT_FALSE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::nullopt);

  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.flush_unix_sockets();
  EXPECT_TRUE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::optional<std::string>(":4"));
}

TEST(GamescopeProcessOwnershipTests, OnlyAListeningRowCanBeSelected) {
  owned_socket_tree_t owned;
  // A connection without its listener, held by the owned processes: nothing
  // can connect through the pathname any more.
  owned.tree.add_unix_row("00000000", "03", 510, owned.gamescope_socket.string());
  owned.tree.add_unix_row("00000000", "03", 614, owned.x4.string());
  owned.tree.flush_unix_sockets();
  EXPECT_FALSE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::nullopt);
  EXPECT_TRUE(gp::socket_has_live_holder(owned.gamescope_socket, paths_for(owned.tree)));

  // Bound but not listening.
  owned.tree.unix_rows.clear();
  owned.tree.add_unix_row("00000000", "01", 500, owned.gamescope_socket.string());
  owned.tree.add_unix_row("00000000", "01", 604, owned.x4.string());
  owned.tree.flush_unix_sockets();
  EXPECT_FALSE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::nullopt);

  // Any other row shape beside the listener fails closed.
  owned.tree.unix_rows.clear();
  owned.tree.add_unix_socket(500, owned.gamescope_socket);
  owned.tree.add_unix_row("00000000", "04", 0, owned.gamescope_socket.string());
  owned.tree.add_unix_socket(604, owned.x4);
  owned.tree.add_unix_row("00000000", "04", 0, owned.x4.string());
  owned.tree.flush_unix_sockets();
  EXPECT_FALSE(owned.owns_gamescope_socket());
  EXPECT_EQ(owned.x11_display(), std::nullopt);
}

TEST(GamescopeProcessOwnershipTests, ReclaimsFilesystemResidueWithoutListener) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(gamescope_socket).put('\n');
  std::ofstream(lock_path).put('\n');
  tree.flush_unix_sockets();  // header only — no listener row

  EXPECT_FALSE(gp::socket_has_live_holder(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_FALSE(fs::exists(gamescope_socket));
  EXPECT_TRUE(fs::exists(lock_path));
}

TEST(GamescopeProcessOwnershipTests, RefusesReclaimWhenWaylandLockIsMissing) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(gamescope_socket).put('\n');
  tree.flush_unix_sockets();

  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));
  EXPECT_FALSE(fs::exists(lock_path));
}

TEST(GamescopeProcessOwnershipTests, RefusesReplacementLockWhileDeletedLockIsHeld) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(gamescope_socket).put('\n');
  std::ofstream(lock_path).put('\n');
  tree.flush_unix_sockets();
  const auto fd_dir = tree.proc / "990" / "fd";
  fs::create_directories(fd_dir);
  fs::create_symlink(lock_path.string() + " (deleted)", fd_dir / "8");

  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));
  EXPECT_TRUE(fs::exists(lock_path));
}

TEST(GamescopeProcessOwnershipTests, RefusesLockReplacementBetweenValidationAndUnlink) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(gamescope_socket).put('\n');
  std::ofstream(lock_path).put('\n');
  tree.flush_unix_sockets();
  auto paths = paths_for(tree);
  paths.before_socket_unlink_for_tests = [&]() {
    fs::remove(lock_path);
    std::ofstream(lock_path).put('\n');
  };

  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths));
  EXPECT_TRUE(fs::exists(gamescope_socket));
  EXPECT_TRUE(fs::exists(lock_path));
}

TEST(GamescopeProcessOwnershipTests, RefusesSocketReplacementBeforeUnlink) {
  fake_proc_tree_t tree;
  const auto socket = tree.runtime / "gamescope-0";
  std::ofstream(socket).put('\n');
  std::ofstream(socket.string() + ".lock").put('\n');
  tree.flush_unix_sockets();
  auto paths = paths_for(tree);
  paths.before_socket_unlink_for_tests = [&]() {
    fs::remove(socket);
    std::ofstream(socket).put('x');
  };
  EXPECT_FALSE(gp::remove_orphan_socket(socket, paths));
  EXPECT_TRUE(fs::exists(socket));
}

TEST(GamescopeProcessOwnershipTests, MissingSocketDoesNotUnlinkPotentiallyHeldLock) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(lock_path).put('\n');

  EXPECT_TRUE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(lock_path));
}

TEST(GamescopeProcessOwnershipTests, HeldWaylandSocketLockBlocksReclaim) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  const fs::path lock_path {gamescope_socket.string() + ".lock"};
  std::ofstream(gamescope_socket).put('\n');
  tree.flush_unix_sockets();

  const int lock_fd = open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  ASSERT_GE(lock_fd, 0);
  ASSERT_EQ(flock(lock_fd, LOCK_EX | LOCK_NB), 0);

  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));

  EXPECT_EQ(flock(lock_fd, LOCK_UN), 0);
  EXPECT_EQ(close(lock_fd), 0);
}

TEST(GamescopeProcessOwnershipTests, RefusesKernelSocketRowWithoutVisibleHolder) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  std::ofstream(gamescope_socket.string() + ".lock").put('\n');
  tree.add_unix_socket(700, gamescope_socket);
  tree.flush_unix_sockets();
  // Procfs permissions can hide the holder. A kernel row is still unsafe.

  EXPECT_TRUE(gp::socket_has_live_holder(gamescope_socket, paths_for(tree)));
  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));
}

TEST(GamescopeProcessOwnershipTests, RefusesReclaimWhenProcEnumerationIsUnavailable) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  std::ofstream(gamescope_socket).put('\n');
  std::ofstream(gamescope_socket.string() + ".lock").put('\n');
  tree.flush_unix_sockets();
  auto paths = paths_for(tree);
  paths.proc_root = tree.root / "missing-proc";

  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths));
  EXPECT_TRUE(fs::exists(gamescope_socket));
}

TEST(GamescopeProcessOwnershipTests, RefusesReclaimWhenProcSocketMetadataIsUnavailable) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  std::ofstream(gamescope_socket).put('\n');
  std::ofstream(gamescope_socket.string() + ".lock").put('\n');
  auto paths = paths_for(tree);
  paths.proc_net_unix = tree.proc / "net" / "missing-unix";

  EXPECT_TRUE(gp::socket_has_live_holder(gamescope_socket, paths));
  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths));
  EXPECT_TRUE(fs::exists(gamescope_socket));
}

TEST(GamescopeProcessOwnershipTests, RefusesLiveUnownedSocketReclaim) {
  fake_proc_tree_t tree;
  const auto gamescope_socket = tree.runtime / "gamescope-0";
  std::ofstream(gamescope_socket.string() + ".lock").put('\n');
  tree.add_unix_socket(701, gamescope_socket);
  tree.flush_unix_sockets();
  tree.add_process(440, 1, 9400, {"/usr/bin/gamescope", "--backend=headless"}, {701});

  EXPECT_TRUE(gp::socket_has_live_holder(gamescope_socket, paths_for(tree)));
  EXPECT_FALSE(gp::remove_orphan_socket(gamescope_socket, paths_for(tree)));
  EXPECT_TRUE(fs::exists(gamescope_socket));
}

namespace {
  /// Residue a drained gamescope leaves: its socket and its unlocked lock file, with no kernel row.
  struct drained_residue_t {
    fake_proc_tree_t tree;
    fs::path socket = tree.runtime / "gamescope-0";
    fs::path lock = socket.string() + ".lock";

    drained_residue_t() {
      std::ofstream(socket).put('\n');
      std::ofstream(lock).put('\n');
      tree.flush_unix_sockets();
    }

    /// A same-UID process whose fd table cannot be read: "fd" is not a directory.
    void add_hidden_process(int pid) {
      fs::create_directories(tree.proc / std::to_string(pid));
      std::ofstream(tree.proc / std::to_string(pid) / "fd").put('\n');
    }

    /// A same-UID process whose fd directory lists, but one of whose links cannot be read.
    void add_process_with_unreadable_link(int pid) {
      const auto fd = tree.proc / std::to_string(pid) / "fd";
      fs::create_directories(fd);
      fs::create_symlink("pipe:[42]", fd / "0");
      std::ofstream(fd / "1").put('\n');  // not a link: readlink fails as it does under EACCES
    }

    std::uint64_t inode_of(const fs::path &path) const {
      struct stat path_stat {};
      EXPECT_EQ(lstat(path.c_str(), &path_stat), 0);
      return path_stat.st_ino;
    }

    /// An inode number no file under the runtime directory has.
    std::uint64_t unnamed_inode() const {
      std::uint64_t candidate = inode_of(lock) + 1000003;
      for (const auto &entry : fs::recursive_directory_iterator(tree.runtime)) {
        candidate = std::max(candidate, inode_of(entry.path()) + 1000003);
      }
      return candidate;
    }
  };
}  // namespace

TEST(GamescopeProcessOwnershipTests, ReclaimsResidueBesideSameUserProcessesWhoseFdsAreHidden) {
  // #796: on KDE, kwin_wayland, (sd-pam), polkit-kde-auth, ssh-agent and sshd-session hide their fd
  // tables, and systemd --user refuses readlink. No process held gamescope-0 and its lock was free,
  // yet every reclaim was refused and the next launch got 503.
  drained_residue_t residue;
  residue.add_hidden_process(4180);
  residue.add_process_with_unreadable_link(3224);

  EXPECT_TRUE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_FALSE(fs::exists(residue.socket));
  EXPECT_TRUE(fs::exists(residue.lock));
}

TEST(GamescopeProcessOwnershipTests, LocksOnNamedFilesAndReadableHoldersDoNotBlockReclaim) {
  drained_residue_t residue;
  // A hidden compositor holds its own named lock, as kwin_wayland holds wayland-1.lock.
  residue.add_hidden_process(4180);
  const auto kwin_lock = residue.tree.runtime / "wayland-1.lock";
  std::ofstream(kwin_lock).put('\n');
  residue.tree.add_held_lock(4180, residue.inode_of(kwin_lock), residue.lock);
  // A readable process holds a lock on a file deleted from here; its fds name no Wayland lock.
  residue.tree.add_process(6679, 1, 777, {"/usr/bin/bwrap"});
  residue.tree.add_held_lock(6679, residue.unnamed_inode(), residue.lock);

  EXPECT_TRUE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_FALSE(fs::exists(residue.socket));
  EXPECT_TRUE(fs::exists(residue.lock));
}

TEST(GamescopeProcessOwnershipTests, AHiddenHolderOfALockOnADeletedFileBlocksReclaim) {
  // The kernel's lock table is readable evidence: a hidden process holding a lock on an inode with
  // no name here may be the unlinked predecessor of gamescope-0.lock.
  drained_residue_t residue;
  residue.add_hidden_process(4180);
  residue.tree.add_held_lock(4180, residue.unnamed_inode(), residue.lock);

  EXPECT_FALSE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_TRUE(fs::exists(residue.socket));
  EXPECT_TRUE(fs::exists(residue.lock));
}

TEST(GamescopeProcessOwnershipTests, AnUnreadableLockTableBlocksReclaim) {
  drained_residue_t residue;
  residue.add_hidden_process(4180);
  fs::remove(residue.tree.proc / "locks");

  EXPECT_FALSE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_TRUE(fs::exists(residue.socket));
}

TEST(GamescopeProcessOwnershipTests, AGenuinelyHeldSocketStillBlocksReclaimBesideHiddenProcesses) {
  drained_residue_t residue;
  residue.add_hidden_process(4180);
  residue.tree.add_unix_socket(702, residue.socket);
  residue.tree.flush_unix_sockets();

  EXPECT_FALSE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_TRUE(fs::exists(residue.socket));

  // And a held lock blocks it too, whoever holds it.
  residue.tree.replace_unix_socket(0, residue.tree.runtime / "unrelated");
  residue.tree.flush_unix_sockets();
  const int lock_fd = open(residue.lock.c_str(), O_RDWR | O_CLOEXEC);
  ASSERT_GE(lock_fd, 0);
  ASSERT_EQ(flock(lock_fd, LOCK_EX | LOCK_NB), 0);
  EXPECT_FALSE(gp::remove_orphan_socket(residue.socket, paths_for(residue.tree)));
  EXPECT_TRUE(fs::exists(residue.socket));
  EXPECT_EQ(flock(lock_fd, LOCK_UN), 0);
  EXPECT_EQ(close(lock_fd), 0);
}
#endif

// Nested gamescope detection for issue #422. A gamescope launched inside the
// private compositor connects to it as a client. The reported game then stalled
// behind a Gamescope WSI dialog that was outside the captured surface, making
// the session look alive but unresponsive. Detection reads the running process
// because the app's configured command may be a wrapper script that never
// mentions gamescope.

TEST(GamescopeProcessNestingTests, FindsAGamescopeClientOfThePrivateCompositor) {
  fake_proc_tree_t tree;
  tree.add_process(4242, 1, 100, {"gamescope", "--steam", "-W", "1920", "-H", "1080"}, {}, {}, -1, -1,
                   {{"WAYLAND_DISPLAY", "wayland-1"}});

  const auto nested = gp::nested_gamescope_client("wayland-1", paths_for(tree));
  ASSERT_TRUE(nested.has_value());
  EXPECT_EQ(*nested, 4242);
}

TEST(GamescopeProcessNestingTests, IgnoresAGamescopeOnADifferentDisplay) {
  fake_proc_tree_t tree;
  // Polaris' own gamescope owns its display rather than connecting to the
  // private compositor's, which is what makes the supported case distinguishable.
  tree.add_process(4242, 1, 100, {"gamescope", "--backend=headless"}, {}, {}, -1, -1,
                   {{"WAYLAND_DISPLAY", "gamescope-0"}});

  EXPECT_FALSE(gp::nested_gamescope_client("wayland-1", paths_for(tree)).has_value());
}

TEST(GamescopeProcessNestingTests, IgnoresNonGamescopeClientsOfTheSameDisplay) {
  fake_proc_tree_t tree;
  tree.add_process(4242, 1, 100, {"steam", "-gamepadui"}, {}, {}, -1, -1,
                   {{"WAYLAND_DISPLAY", "wayland-1"}});

  EXPECT_FALSE(gp::nested_gamescope_client("wayland-1", paths_for(tree)).has_value());
}

TEST(GamescopeProcessNestingTests, FindsAWrapperLaunchedNixWrappedGamescope) {
  fake_proc_tree_t tree;
  // The reported configuration pointed the app's detached command at a shell
  // script, so argv carries the script rather than gamescope. Identifying by
  // executable is what makes that case visible.
  tree.add_process(4242, 1, 100, {"/opt/launchers/big-picture.sh"}, {},
                   "/nix/store/abc/bin/.gamescope-wrapped", -1, -1,
                   {{"WAYLAND_DISPLAY", "wayland-1"}});

  const auto nested = gp::nested_gamescope_client("wayland-1", paths_for(tree));
  ASSERT_TRUE(nested.has_value());
  EXPECT_EQ(*nested, 4242);
}

TEST(GamescopeProcessNestingTests, ReportsNothingWithoutASocketOrProcTree) {
  fake_proc_tree_t tree;
  tree.add_process(4242, 1, 100, {"gamescope"}, {}, {}, -1, -1, {{"WAYLAND_DISPLAY", "wayland-1"}});

  EXPECT_FALSE(gp::nested_gamescope_client("", paths_for(tree)).has_value());

  auto missing = paths_for(tree);
  missing.proc_root = tree.root / "missing-proc";
  EXPECT_FALSE(gp::nested_gamescope_client("wayland-1", missing).has_value());
}

TEST(GamescopeProcessTrayDisplayTests, TheTrayStaysOffTheXwaylandOfTheGamescopePolarisStarted) {
  fake_proc_tree_t tree;
  const auto owned_x4 = tree.x11 / "X4";
  tree.add_unix_socket(604, owned_x4);
  tree.flush_unix_sockets();
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend", "headless"}, {});
  tree.add_process(411, 410, 9002, {"/usr/bin/Xwayland", ":4"}, {604});
  const auto marker_path = tree.runtime / "polaris-gamescope.pid";
  ASSERT_TRUE(gp::write_marker(marker_path, {
    .pid = 410, .start_time = 9001, .role = "idle", .executable = "/usr/bin/gamescope"
  }));

  // #744: stopping that gamescope took DISPLAY with it and Xlib ended Polaris from the tray's loop.
  for (const auto *display : {":4", ":4.0", "unix:4"}) {
    const auto reason = gp::display_polaris_restarts(display, "KDE", false, marker_path, paths_for(tree));
    ASSERT_TRUE(reason.has_value()) << display;
    EXPECT_NE(reason->find("idle gamescope Polaris started"), std::string::npos) << *reason;
  }
}

TEST(GamescopeProcessTrayDisplayTests, AGamescopeHostKeepsTheTrayOffBeforeItsCompositorIsUp) {
  fake_proc_tree_t tree;
  const auto marker_path = tree.runtime / "polaris-gamescope.pid";

  EXPECT_TRUE(gp::display_polaris_restarts(":0", "gamescope", true, marker_path, paths_for(tree)).has_value());
  // The same desktop name without the gamescope setting is somebody else's gamescope.
  EXPECT_FALSE(gp::display_polaris_restarts(":0", "gamescope", false, marker_path, paths_for(tree)).has_value());
}

TEST(GamescopeProcessTrayDisplayTests, AnyOtherDisplayKeepsItsTray) {
  fake_proc_tree_t tree;
  const auto owned_x4 = tree.x11 / "X4";
  const auto host_x0 = tree.x11 / "X0";
  tree.add_unix_socket(604, owned_x4);
  tree.add_unix_socket(600, host_x0);
  tree.flush_unix_sockets();
  tree.add_process(410, 1, 9001, {"/usr/bin/gamescope", "--backend", "headless"}, {});
  tree.add_process(411, 410, 9002, {"/usr/bin/Xwayland", ":4"}, {604});
  tree.add_process(99, 1, 100, {"/usr/bin/Xwayland", ":0"}, {600});
  const auto marker_path = tree.runtime / "polaris-gamescope.pid";
  ASSERT_TRUE(gp::write_marker(marker_path, {
    .pid = 410, .start_time = 9001, .role = "idle", .executable = "/usr/bin/gamescope"
  }));

  // A desktop's own Xwayland, a gamescope mode pointed at the desktop, and no DISPLAY at all.
  EXPECT_FALSE(gp::display_polaris_restarts(":0", "KDE", false, marker_path, paths_for(tree)).has_value());
  EXPECT_FALSE(gp::display_polaris_restarts(":0", "KDE", true, marker_path, paths_for(tree)).has_value());
  EXPECT_FALSE(gp::display_polaris_restarts("", "gamescope", true, marker_path, paths_for(tree)).has_value());
}
