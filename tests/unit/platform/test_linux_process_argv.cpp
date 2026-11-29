/**
 * @file tests/unit/platform/test_linux_process_argv.cpp
 * @brief Regression coverage for shell-free Linux child process launches.
 */
#include <gtest/gtest.h>
#include <thread>

#ifdef __linux__

#include "../../tests_paths.h"
#include "src/platform/common.h"
#include "src/platform/linux/misc.h"
#include "src/platform/linux/stream_runtime.h"

#include <boost/filesystem/path.hpp>
#include <boost/process/v1/environment.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

TEST(LinuxProcessArgv, PreservesShellMetacharactersAsLiteralArguments) {
  constexpr auto value = "output.HDMI-A-1; exit 99";
  EXPECT_EQ(platf::run_process_argv({"test", value, "=", value}), 0);
}

TEST(LinuxProcessArgv, ReturnsChildExitStatus) {
  EXPECT_EQ(platf::run_process_argv({"sh", "-c", "exit 7"}), 7);
}

TEST(LinuxProcessArgv, ReportsMissingExecutable) {
  EXPECT_EQ(platf::run_process_argv({"polaris-command-that-does-not-exist"}), 127);
}

TEST(LinuxProcessArgv, CapturesOutputWithoutInterpretingArguments) {
  const auto result = platf::run_process_argv_capture(
    {"printf", "%s", "output.HDMI-A-1; exit 99"}
  );
  EXPECT_EQ(result.exit_status, 0);
  EXPECT_FALSE(result.timed_out);
  EXPECT_FALSE(result.truncated);
  EXPECT_EQ(result.output, "output.HDMI-A-1; exit 99");
}

TEST(LinuxProcessArgv, BoundsCapturedOutput) {
  const auto result = platf::run_process_argv_capture(
    {"printf", "123456789"},
    std::chrono::seconds {1},
    4
  );
  EXPECT_EQ(result.exit_status, 0);
  EXPECT_TRUE(result.truncated);
  EXPECT_EQ(result.output, "1234");
}

TEST(LinuxProcessArgv, TerminatesCapturedProcessAtDeadline) {
  const auto result = platf::run_process_argv_capture(
    {"sleep", "5"},
    std::chrono::milliseconds {20}
  );
  EXPECT_TRUE(result.timed_out);
  EXPECT_EQ(result.exit_status, 124);
}

TEST(LinuxCommandLine, SingleQuotedTokensSplitLikeAShell) {
  const auto argv = platf::posix_command_argv("'/tmp/Eden (x86_64).AppImage' -f -g '/roms/it'\\''s here/Game (USA).nsp'");
  ASSERT_TRUE(argv.has_value());
  EXPECT_EQ(*argv, (std::vector<std::string> {"/tmp/Eden (x86_64).AppImage", "-f", "-g", "/roms/it's here/Game (USA).nsp"}));

  const auto escaped = platf::posix_command_argv("eden -g /roms/Game\\ One.nsp");
  ASSERT_TRUE(escaped.has_value());
  EXPECT_EQ(escaped->back(), "/roms/Game One.nsp");
}

TEST(LinuxCommandLine, PlainAndDoubleQuotedCommandsKeepBoostsSplitter) {
  EXPECT_FALSE(platf::posix_command_argv("eden -f -g /roms/Game.nsp").has_value());
  EXPECT_FALSE(platf::posix_command_argv("eden -f -g \"/roms/Game One.nsp\"").has_value());
  EXPECT_FALSE(platf::posix_command_argv("").has_value());
}

TEST(LinuxCommandLine, TheIsolationWrapperKeepsItsShellChildWhole) {
  const auto argv = platf::posix_command_argv("'/usr/bin/bwrap' --bind / / -- /bin/sh -lc 'eden -f -g '\\''/r/a b.nsp'\\'''");
  ASSERT_TRUE(argv.has_value());
  EXPECT_EQ(argv->front(), "/usr/bin/bwrap");
  EXPECT_EQ(argv->back(), "eden -f -g '/r/a b.nsp'");
}

TEST(LinuxRunCommand, QuotedArgumentsReachTheChildIntact) {
  namespace fs = std::filesystem;
  const auto root = test_paths::root() / "run_command_quotes" / "dir with space";
  fs::remove_all(root.parent_path());
  fs::create_directories(root);
  const auto script = root / "fake emu";
  const auto log = root / "argv.log";
  {
    std::ofstream out(script);
    out << "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"" << log.string() << "\"\n";
  }
  fs::permissions(script, fs::perms::owner_all, fs::perm_options::replace);
  const auto rom = root / "Game One (USA).nsp";
  const auto cmd = "'" + script.string() + "' -f -g '" + rom.string() + "'";

  boost::filesystem::path working_dir {root.string()};
  auto env = boost::this_process::environment();
  std::error_code ec;
  auto child = platf::run_command(false, true, cmd, working_dir, env, nullptr, ec, nullptr);
  ASSERT_FALSE(ec) << ec.message();
  child.wait();
  EXPECT_EQ(child.exit_code(), 0);

  std::ifstream in(log);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  EXPECT_EQ(lines, (std::vector<std::string> {"-f", "-g", rom.string()}));
  fs::remove_all(root.parent_path());
}

TEST(LinuxRunCommand, AMissingProgramReportsAnError) {
  boost::filesystem::path working_dir {"/tmp"};
  auto env = boost::this_process::environment();
  std::error_code ec;
  auto child = platf::run_command(false, true, "polaris-no-such-emulator -g 'x y'", working_dir, env, nullptr, ec, nullptr);
  EXPECT_TRUE(ec);
  EXPECT_FALSE(child.valid());
}

TEST(GamescopeRuntime, ClosesInheritedDescriptorsBeforeExec) {
  EXPECT_TRUE(stream_runtime::gamescope_runtime_closes_inherited_descriptors_for_tests());
}

namespace {
  std::vector<std::string> gamescope_flags(const std::vector<std::string> &argv) {
    const auto end = std::find(argv.begin(), argv.end(), "--");
    return {argv.begin(), end};
  }

  bool has_flag(const std::vector<std::string> &argv, std::string_view flag) {
    const auto flags = gamescope_flags(argv);
    return std::find(flags.begin(), flags.end(), flag) != flags.end();
  }
}  // namespace

TEST(GamescopeRuntime, SteamIntegrationIsTheOnlyFlagASteamLaunchAdds) {
  // Issue #800: under --steam, gamescope focuses only windows with a Steam app
  // ID, so a non-Steam app's window was never shown.
  stream_runtime::start_params_t steam {};
  steam.width = 2560;
  steam.height = 1440;
  steam.refresh_hz = 120;
  auto other = steam;
  other.steam_integration = false;

  const auto with_steam = stream_runtime::gamescope_runtime_argv_for_tests("/usr/bin/gamescope", steam, false);
  const auto without_steam = stream_runtime::gamescope_runtime_argv_for_tests("/usr/bin/gamescope", other, false);

  EXPECT_TRUE(has_flag(with_steam, "--steam"));
  EXPECT_FALSE(has_flag(without_steam, "--steam"));

  auto expected = with_steam;
  expected.erase(std::find(expected.begin(), expected.end(), "--steam"));
  EXPECT_EQ(without_steam, expected);
  EXPECT_EQ(
    without_steam,
    (std::vector<std::string> {
      "/usr/bin/gamescope", "--backend", "headless", "--expose-wayland", "--xwayland-count", "2",
      "-W", "2560", "-H", "1440", "-r", "120", "-w", "2560", "-h", "1440", "--", "sleep", "infinity",
    })
  );
}

TEST(GamescopeRuntime, ArgvKeepsHdrAndTheGameCommandWithoutSteamIntegration) {
  stream_runtime::start_params_t params {};
  params.width = 100;
  params.height = 100;
  params.refresh_hz = 10;
  params.steam_integration = false;
  params.game_cmd = "ffplay -fs 'chart; not a flag --steam'";

  const auto argv = stream_runtime::gamescope_runtime_argv_for_tests("/opt/gamescope", params, true);

  EXPECT_FALSE(has_flag(argv, "--steam"));
  EXPECT_TRUE(has_flag(argv, "--hdr-enabled"));
  EXPECT_EQ(
    argv,
    (std::vector<std::string> {
      "/opt/gamescope", "--backend", "headless", "--expose-wayland", "--xwayland-count", "2",
      "-W", "640", "-H", "480", "-r", "30", "-w", "640", "-h", "480", "--hdr-enabled",
      "--", "bash", "-lc", "ffplay -fs 'chart; not a flag --steam'",
    })
  ) << "sizes below the floor are raised as before, and the command stays one argument";
}

TEST(GamescopeRuntime, StartParametersDefaultToSteamIntegration) {
  EXPECT_TRUE(stream_runtime::start_params_t {}.steam_integration)
    << "callers that do not choose keep the --steam runtime they always had";
}

TEST(LinuxProcessArgv, AlreadyCancelledCommandsDoNotLaunch) {
  std::stop_source stop;
  stop.request_stop();
  const auto result = platf::run_process_argv_capture({"printf", "must not run"},
    std::chrono::seconds(5), 4096, stop.get_token());
  EXPECT_TRUE(result.cancelled);
  EXPECT_EQ(result.exit_status, 125);
  EXPECT_TRUE(result.output.empty());
}

TEST(LinuxProcessArgv, CancellationCannotBeStarvedByContinuousOutput) {
  std::stop_source stop;
  std::jthread cancel([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop.request_stop();
  });
  const auto started = std::chrono::steady_clock::now();
  const auto result = platf::run_process_argv_capture({"yes"},
    std::chrono::seconds(10), 64, stop.get_token());
  EXPECT_TRUE(result.cancelled);
  EXPECT_FALSE(result.timed_out);
  EXPECT_LE(result.output.size(), 64U);
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(3));
}

#endif
