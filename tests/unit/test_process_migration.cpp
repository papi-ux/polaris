#include "../tests_common.h"
#include "../tests_log_capture.h"
#include "../tests_paths.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <src/adaptive_bitrate.h>
#include <src/ai_optimizer.h>
#include <src/file_handler.h>
#include <src/library_catalog.h>
#include <src/nvhttp.h>
#include <src/process.h>
#include <src/launch_failure.h>
#ifdef __linux__
  #include <src/platform/linux/cage_display_router.h>
  #include <src/platform/linux/game_mode_host.h>
  #include <src/platform/linux/stream_display_policy.h>
#endif
#include <src/stream_stats.h>

TEST(ProcessMigrationTests, LaunchAsV15MapsLegacyFlagsAndPreservesStoredUnknownsAndTypes) {
  const auto fixture_path = std::filesystem::path {POLARIS_SOURCE_DIR} / "tests/fixtures/app-launch-as-v1.json";
  const auto fixture = nlohmann::json::parse(file_handler::read_file(fixture_path.string().c_str()));
  auto entries = nlohmann::json::array();
  int index = 0;
  for (const auto &row : fixture.at("legacy")) {
    auto entry = row.at("entry");
    entry["name"] = "Launch as fixture " + std::to_string(index);
    entry["uuid"] = "00000000-0000-4000-8000-" + std::string(11 - std::to_string(index).size(), '0') + std::to_string(index) + "1";
    entries.push_back(entry);
    ++index;
  }
  const auto file_path = test_paths::root() / "launch_as_v15_fixture.json";
  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), nlohmann::json {{"version", 14}, {"apps", entries}}.dump(2)), 0);
  auto parsed = proc::parse(file_path.string());
  ASSERT_TRUE(parsed.has_value());
  const auto migrated = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(migrated.at("version"), 15);
  ASSERT_EQ(migrated.at("apps").size(), entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto &row = fixture.at("legacy").at(i);
    const auto &before = entries.at(i);
    const auto &after = migrated.at("apps").at(i);
    SCOPED_TRACE(row.at("case").get<std::string>());
    if (!before.contains("launch-as")) {
      EXPECT_EQ(after.value("launch-as", nlohmann::json()), row.at("launch_as"));
      EXPECT_EQ(after.value("launch-as-basis", nlohmann::json()), row.at("basis"));
    } else {
      EXPECT_EQ(after.at("launch-as"), before.at("launch-as"));
      EXPECT_EQ(after.contains("launch-as-basis"), before.contains("launch-as-basis"));
      if (before.contains("launch-as-basis")) { EXPECT_EQ(after.at("launch-as-basis"), before.at("launch-as-basis")); }
    }
    for (const auto key : {"desktop-mirror", "virtual-display"}) {
      EXPECT_EQ(after.contains(key), before.contains(key));
      if (before.contains(key)) { EXPECT_EQ(after.at(key), before.at(key)); }
    }
    const auto &apps = parsed->get_apps();
    const auto expected_name = before.at("name").get<std::string>();
    const auto found = std::find_if(apps.begin(), apps.end(), [&](const proc::ctx_t &app) { return app.name == expected_name; });
    ASSERT_NE(found, apps.end());
    EXPECT_EQ(found->launch_as, row.at("launch_as").get<std::string>());
    EXPECT_EQ(found->desktop_mirror, row.at("launch_as").get<std::string>() == "desktop_display");
    EXPECT_EQ(found->virtual_display, row.at("launch_as").get<std::string>() == "host_virtual_display");
  }
}

TEST(ProcessMigrationTests, LaunchAsFixtureNormalizationAndWritesDeriveConsistentViews) {
  const auto fixture_path = std::filesystem::path {POLARIS_SOURCE_DIR} / "tests/fixtures/app-launch-as-v1.json";
  const auto fixture = nlohmann::json::parse(file_handler::read_file(fixture_path.string().c_str()));
  for (const auto &row : fixture.at("legacy")) {
    SCOPED_TRACE(row.at("case").get<std::string>());
    EXPECT_EQ(proc::normalize_launch_as(row.at("entry")), row.at("launch_as").get<std::string>());
    EXPECT_EQ(proc::legacy_basis(row.at("entry")), row.at("basis").get<std::string>());
  }
  for (const auto &row : fixture.at("writes")) {
    auto entry = nlohmann::json {{"desktop-mirror", true}, {"virtual-display", true}, {"name", "Write fixture"}, {"keep", "metadata"}};
    const auto mode = row.at("launch_as").get<std::string>();
    proc::write_launch_as(entry, mode);
    EXPECT_EQ(entry.at("launch-as"), row.at("launch_as"));
    EXPECT_EQ(entry.at("launch-as-basis"), row.at("launch-as-basis"));
    EXPECT_EQ(entry.at("desktop-mirror"), row.at("desktop-mirror"));
    EXPECT_EQ(entry.at("virtual-display"), row.at("virtual-display"));
    EXPECT_EQ(entry.at("keep"), "metadata");
    EXPECT_EQ(proc::normalize_launch_as(entry), mode);
    proc::ctx_t app;
    proc::set_launch_as(app, mode);
    EXPECT_EQ(app.launch_as, mode);
    EXPECT_EQ(app.desktop_mirror, row.at("desktop-mirror").get<bool>());
    EXPECT_EQ(app.virtual_display, row.at("virtual-display").get<bool>());
  }
}

#ifdef __linux__
  #include <csignal>
  #include <fcntl.h>
  #include <poll.h>
  #include <pthread.h>
  #include <sys/prctl.h>
  #include <sys/syscall.h>
  #include <sys/wait.h>
  #include <unistd.h>
#endif

namespace {
#ifdef __linux__
  // std::filesystem::equivalent needs both paths to exist before it will answer.
  // A hardcoded /dev node cannot carry a pairing assertion: CI runners have no
  // /dev/dri, equivalent fails with an error_code, and device_nodes_match then
  // correctly reports "unknown" rather than true. The JSON field is null in that
  // case, and EXPECT_TRUE throws type_error.302 on a null.
  struct TempFileGuard {
    explicit TempFileGuard(const std::string &label) {
      static int counter = 0;
      path = std::filesystem::temp_directory_path() /
        ("polaris-process-migration-" + label + "-" + std::to_string(++counter));
      std::ofstream(path).close();
    }

    ~TempFileGuard() {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }

    std::string string() const {
      return path.string();
    }

    std::filesystem::path path;
  };

  volatile std::sig_atomic_t sigusr1_interruptions = 0;

  void record_sigusr1_interrupt(int) {
    sigusr1_interruptions = sigusr1_interruptions + 1;
  }

  struct linux_child_guard_t {
    explicit linux_child_guard_t(pid_t child_pid): pid(child_pid) {}
    linux_child_guard_t(const linux_child_guard_t &) = delete;
    linux_child_guard_t &operator=(const linux_child_guard_t &) = delete;

    ~linux_child_guard_t() {
      terminate_and_reap();
    }

    pid_t wait(int *status, int options) {
      if (pid <= 0 || reaped) {
        errno = ECHILD;
        return -1;
      }
      pid_t result;
      do {
        result = waitpid(pid, status, options);
      } while (result < 0 && errno == EINTR);
      if (result == pid || (result < 0 && errno == ECHILD)) {
        reaped = true;
      }
      return result;
    }

    pid_t terminate_and_reap(int *status_out = nullptr) {
      if (pid <= 0 || reaped) {
        errno = ECHILD;
        return -1;
      }
      int local_status = 0;
      int *status = status_out != nullptr ? status_out : &local_status;
      auto observed = wait(status, WNOHANG);
      if (observed == 0) {
        (void) kill(pid, SIGKILL);
        observed = wait(status, 0);
      }
      return observed;
    }

    pid_t pid = -1;
    bool reaped = false;
  };

  struct linux_fd_guard_t {
    explicit linux_fd_guard_t(int descriptor): fd(descriptor) {}
    linux_fd_guard_t(const linux_fd_guard_t &) = delete;
    linux_fd_guard_t &operator=(const linux_fd_guard_t &) = delete;

    ~linux_fd_guard_t() {
      if (fd >= 0) {
        close(fd);
      }
    }

    int fd = -1;
  };

  // A fixture descendant can leave its root's process group. Keep its exact
  // pidfd alive until all assertions unwind, including a failed cleanup call.
  struct linux_pidfd_child_guard_t: linux_fd_guard_t {
    explicit linux_pidfd_child_guard_t(int descriptor): linux_fd_guard_t(descriptor) {}
    linux_pidfd_child_guard_t(const linux_pidfd_child_guard_t &) = delete;
    linux_pidfd_child_guard_t &operator=(const linux_pidfd_child_guard_t &) = delete;

    ~linux_pidfd_child_guard_t() {
      if (fd >= 0) {
        (void) syscall(SYS_pidfd_send_signal, fd, SIGKILL, nullptr, 0);
      }
    }
  };

  bool wait_for_fd_event(int fd, short events, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    pollfd descriptor {fd, events, 0};
    for (;;) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()
      );
      if (remaining.count() <= 0) {
        return false;
      }
      const int result = poll(&descriptor, 1, static_cast<int>(remaining.count()));
      if (result > 0) {
        return (descriptor.revents & events) != 0;
      }
      if (result == 0 || errno != EINTR) {
        return false;
      }
    }
  }

  bool wait_for_pidfd_exit(int pidfd, std::chrono::milliseconds timeout) {
    return wait_for_fd_event(pidfd, POLLIN, timeout);
  }

  struct sigusr1_interrupt_guard_t {
    sigusr1_interrupt_guard_t() {
      struct sigaction action {};
      action.sa_handler = record_sigusr1_interrupt;
      sigemptyset(&action.sa_mask);
      action.sa_flags = 0;
      if (sigaction(SIGUSR1, &action, &previous_action) != 0) {
        return;
      }

      sigemptyset(&signal_set);
      sigaddset(&signal_set, SIGUSR1);
      if (pthread_sigmask(SIG_UNBLOCK, &signal_set, &previous_mask) != 0) {
        (void) sigaction(SIGUSR1, &previous_action, nullptr);
        return;
      }
      installed = true;
    }

    ~sigusr1_interrupt_guard_t() {
      (void) restore();
    }

    bool restore() {
      if (!installed) {
        return true;
      }
      if (pthread_sigmask(SIG_BLOCK, &signal_set, nullptr) != 0) {
        return false;
      }
      const timespec no_wait {};
      for (;;) {
        int result = -1;
        if (forced_drain_interruptions > 0) {
          --forced_drain_interruptions;
          errno = EINTR;
        } else {
          result = sigtimedwait(&signal_set, nullptr, &no_wait);
        }
        if (result == SIGUSR1 || (result < 0 && errno == EINTR)) {
          continue;
        }
        if (result < 0 && errno == EAGAIN) {
          break;
        }
        return false;
      }
      if (sigaction(SIGUSR1, &previous_action, nullptr) != 0) {
        return false;
      }
      if (pthread_sigmask(SIG_SETMASK, &previous_mask, nullptr) != 0) {
        return false;
      }
      installed = false;
      return true;
    }

    bool installed = false;
    int forced_drain_interruptions = 1;
    sigset_t signal_set {};
    sigset_t previous_mask {};
    struct sigaction previous_action {};
  };

  struct linux_cage_compositor_guard_t {
    linux_cage_compositor_guard_t():
        adapter_name(config::video.adapter_name),
        auto_manage_displays(config::video.linux_display.auto_manage_displays),
        use_cage_compositor(config::video.linux_display.use_cage_compositor),
        prefer_gpu_native_capture(config::video.linux_display.prefer_gpu_native_capture) {}

    ~linux_cage_compositor_guard_t() {
      config::video.adapter_name = adapter_name;
      config::video.linux_display.auto_manage_displays = auto_manage_displays;
      config::video.linux_display.use_cage_compositor = use_cage_compositor;
      config::video.linux_display.prefer_gpu_native_capture = prefer_gpu_native_capture;
    }

    std::string adapter_name;
    bool auto_manage_displays;
    bool use_cage_compositor;
    bool prefer_gpu_native_capture;
  };
#endif

  struct auto_quality_guard_t {
    bool ai_enabled;
    bool adaptive_enabled;

    auto_quality_guard_t():
        ai_enabled(ai_optimizer::is_enabled()),
        adaptive_enabled(adaptive_bitrate::is_enabled()) {}

    ~auto_quality_guard_t() {
      ai_optimizer::set_enabled(ai_enabled);
      adaptive_bitrate::set_enabled(adaptive_enabled);
    }
  };

  constexpr const char *expected_steam_shutdown_command() {
#ifdef __linux__
    return "setsid -f steam -shutdown";
#else
    return "setsid steam -shutdown";
#endif
  }

  std::string read_source_file_for_contract(const char *relative_path) {
    const auto path = std::filesystem::path(POLARIS_SOURCE_DIR) / relative_path;
    std::ifstream in(path);
    if (!in) {
      return {};
    }
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
  }

  /**
   * @brief Collapse whitespace runs so a call's arguments can be matched without
   *        pinning its indentation.
   *
   * These contract tests assert which arguments a call is given, not how the
   * call is wrapped. Matching raw source text makes them fail on reformatting or
   * on the extra indent that comes from nesting the call one block deeper, which
   * says nothing about the contract.
   */
  std::string collapse_whitespace(std::string_view source) {
    std::string collapsed;
    collapsed.reserve(source.size());
    bool in_space = false;
    for (const char ch : source) {
      if (std::isspace(static_cast<unsigned char>(ch))) {
        in_space = true;
        continue;
      }
      if (in_space && !collapsed.empty()) {
        collapsed.push_back(' ');
      }
      in_space = false;
      collapsed.push_back(ch);
    }
    return collapsed;
  }

  /**
   * @brief The arguments of a call, from just after its opening parenthesis to the one that
   *        closes it, split at its own commas with whitespace collapsed.
   *
   * Empty when the call never closes.
   */
  std::vector<std::string> call_arguments(std::string_view source, std::size_t after_open) {
    std::vector<std::string> arguments;
    std::string current;
    int depth = 0;
    for (auto at = after_open; at < source.size(); ++at) {
      const char ch = source[at];
      if (depth == 0 && (ch == ',' || ch == ')')) {
        arguments.push_back(collapse_whitespace(current));
        if (ch == ')') {
          return arguments;
        }
        current.clear();
        continue;
      }
      if (ch == '(' || ch == '{' || ch == '[') {
        ++depth;
      } else if (ch == ')' || ch == '}' || ch == ']') {
        --depth;
      }
      current.push_back(ch);
    }
    return {};
  }

}  // namespace

TEST(ProcessRuntimeConfigTests, PolarisV1SessionStopContractIsAdvertisedAndRouted) {
  const auto source = read_source_file_for_contract("src/nvhttp.cpp");
  ASSERT_FALSE(source.empty());

  const auto status_start = source.find("auto polarisSessionStatus");
  const auto status_end = source.find("auto polarisStreamPolicy", status_start);
  const auto stop_start = source.find("auto polarisSessionStop");
  const auto stop_end = source.find("// Client session report", stop_start);
  const auto cancel_start = source.find("void cancel(");
  const auto cancel_end = source.find("void appasset(", cancel_start);
  ASSERT_NE(status_start, std::string::npos);
  ASSERT_NE(status_end, std::string::npos);
  ASSERT_NE(stop_start, std::string::npos);
  ASSERT_NE(stop_end, std::string::npos);
  ASSERT_NE(cancel_start, std::string::npos);
  ASSERT_NE(cancel_end, std::string::npos);

  const auto status_handler = source.substr(status_start, status_end - status_start);
  const auto stop_handler = source.substr(stop_start, stop_end - stop_start);
  const auto cancel_handler = source.substr(cancel_start, cancel_end - cancel_start);

  EXPECT_NE(source.find("session_stop_v1"), std::string::npos);
  EXPECT_NE(source.find("/polaris/v1/session/stop"), std::string::npos);
  EXPECT_NE(status_handler.find("PERM::launch"), std::string::npos);
  // The encoder block's codec, encoder and selection with its PyroWave reason, and the Doctor's
  // evidence, answer the stream this response names as session_generation, not whichever stream
  // sampled last or is listed first. Only the helper the encoder tests run writes those keys.
  EXPECT_NE(status_handler.find("session_timing.session_active ? session_timing.session_generation : 0;\n"
                                "      write_session_encoder_identity(\n"
                                "        encoder,\n"
                                "        stats,\n"
                                "        status_snapshot.requested_encoder_backend,\n"
                                "        status_snapshot.effective_encoder_backend,\n"
                                "        status_snapshot.encoder_backend_explicit,\n"
                                "        requester_generation\n"
                                "      );"),
            std::string::npos);
  for (const auto *process_wide : {
         "session_encoder_name(stats)",
         "encoder_selection_json(stats)",
         "encoder[\"active_backend\"] =",
         "encoder[v1::session_encoder::active_backend] =",
         "encoder[\"effective_backend\"] =",
         "encoder[v1::session_encoder::effective_backend] =",
         "encoder[\"selection\"] =",
         "encoder[v1::session_encoder::selection] =",
         "encoder[\"codec\"] =",
         "encoder[v1::session_encoder::codec] =",
       }) {
    EXPECT_EQ(status_handler.find(process_wide), std::string::npos) << process_wide;
  }
  EXPECT_NE(status_handler.find("status_snapshot.game_uuid,\n        requester_generation\n      );"), std::string::npos);
  EXPECT_NE(status_handler.find("get_session_status_view("), std::string::npos);
  EXPECT_NE(status_handler.find("auto status_view = proc::proc.get_session_status_view("), std::string::npos);
  EXPECT_NE(status_handler.find("const auto &status_snapshot = status_view.snapshot"), std::string::npos);
  EXPECT_NE(status_handler.find("display_mode[\"mirror_desktop\"] = status_snapshot.mirror_desktop"), std::string::npos);
  EXPECT_NE(status_handler.find("status_snapshot.force_private_after_desktop_steam_shutdown"), std::string::npos);
  const auto status_view_claim = status_handler.find("get_session_status_view(");
  const auto status_stats_read = status_handler.find("stream_stats::get_current()");
  ASSERT_NE(status_view_claim, std::string::npos);
  ASSERT_NE(status_stats_read, std::string::npos);
  EXPECT_LT(status_view_claim, status_stats_read);
  for (const auto loose_read : {
         "proc::proc.get_session_owner_unique_id()",
         "proc::proc.get_session_owner_device_name()",
         "rtsp_stream::viewer_count()",
         "proc::proc.session_allows_client_commands()",
         "proc::proc.get_last_run_app_name()",
         "proc::proc.get_running_app_uuid()",
         "proc::proc.current_app_has_mangohud()",
         "proc::proc.session_uses_virtual_display()",
         "proc::proc.session_display_mode_is_explicit()"
       }) {
    EXPECT_EQ(status_handler.find(loose_read), std::string::npos);
  }
  // The captured-display helper moved to the shared settings_metadata unit;
  // its two-argument overload must still never read live proc session state.
  const auto metadata_source = read_source_file_for_contract("src/settings_metadata.cpp");
  const auto captured_display_helper_start = metadata_source.find(
    "std::string effective_stream_display_mode_selection(\n    const stream_stats::stats_t &stats,"
  );
  const auto captured_display_helper_end = metadata_source.find(
    "std::string effective_stream_display_mode_selection(const stream_stats::stats_t &stats)",
    captured_display_helper_start
  );
  ASSERT_NE(captured_display_helper_start, std::string::npos);
  ASSERT_NE(captured_display_helper_end, std::string::npos);
  const auto captured_display_helper = metadata_source.substr(
    captured_display_helper_start,
    captured_display_helper_end - captured_display_helper_start
  );
  EXPECT_EQ(captured_display_helper.find("proc::proc.session_uses_virtual_display()"), std::string::npos);
  const auto captured_display_call = status_handler.find("effective_stream_display_mode_selection(");
  const auto captured_display_call_end = status_handler.find(");", captured_display_call);
  const auto captured_virtual_display = status_handler.find(
    "status_snapshot.virtual_display",
    captured_display_call
  );
  ASSERT_NE(captured_display_call, std::string::npos);
  ASSERT_NE(captured_display_call_end, std::string::npos);
  ASSERT_NE(captured_virtual_display, std::string::npos);
  EXPECT_LT(captured_display_call, captured_virtual_display);
  EXPECT_LT(captured_virtual_display, captured_display_call_end);
  EXPECT_NE(status_handler.find("session_stop_outcome_t::allowed"), std::string::npos);
  EXPECT_NE(stop_handler.find("PERM::launch"), std::string::npos);
  EXPECT_NE(stop_handler.find("request_session_shutdown("), std::string::npos);
  EXPECT_NE(stop_handler.find("session_stop_outcome_t::no_active_session"), std::string::npos);
  EXPECT_EQ(stop_handler.find("session_token_matches_value"), std::string::npos);
  EXPECT_EQ(stop_handler.find("request_active_session_shutdown"), std::string::npos);
  EXPECT_EQ(cancel_handler.find("session_token_matches_request"), std::string::npos);
  EXPECT_EQ(cancel_handler.find("request_active_session_shutdown"), std::string::npos);
  // The paired certificate is the owner identity, so an owner cancel must not be
  // held to a sessiontoken match — clients routinely send a stale one. Everyone
  // else still needs the token to match when they supplied one.
  EXPECT_NE(
    collapse_whitespace(cancel_handler)
      .find("prepare_session_shutdown( named_cert_p->uuid, session_token, true, !session_token.empty() && !is_owner )"),
    std::string::npos
  );
  EXPECT_NE(
    collapse_whitespace(stop_handler)
      .find("request_session_shutdown( named_cert_p->uuid, expected_token, can_launch, true )"),
    std::string::npos
  );
}

/**
 * Every paired endpoint that serves session health builds it for the stream of the device it
 * answers, as the session status does. That stream's codec, encoder and selection decide the
 * health's active_encoder, encoder_selection, decoder_risk and safe_codec, the grade, issues and
 * summary that follow from them, and the Doctor built from the health. A call that passed no
 * generation would answer about whichever stream sampled last, Browser Stream's included, and no
 * behaviour test would notice, because none of them runs these handlers.
 */
TEST(ProcessRuntimeConfigTests, PairedSessionHealthAnswersTheStreamOfTheDeviceItDescribes) {
  const auto source = read_source_file_for_contract("src/nvhttp.cpp");
  ASSERT_FALSE(source.empty());

  struct paired_health_t {
    std::string handler;
    // The device the response describes, whose name the health is built for.
    std::string device;
    // The stream that device runs now, or zero when it runs none.
    std::string generation;
  };
  const std::vector<paired_health_t> expected {
    {"polarisSessionStatus", "named_cert_p->", "requester_generation"},
    {"polarisStreamPolicy", "response_client->", "requester_session_generation(response_client->uuid)"},
    {"polarisClientSettings", "rendered_response_client.", "requester_session_generation(rendered_response_client.uuid)"},
    {"polarisDoctorAction", "named_cert_p->", "timing.session_active ? timing.session_generation : 0"},
    {"polarisSetBitrate", "named_cert_p->", "requester_session_generation(named_cert_p->uuid)"},
    {"polarisSetAdaptiveBitrate", "named_cert_p->", "requester_session_generation(named_cert_p->uuid)"},
  };

  // Each handler runs from its declaration to the next one's.
  std::vector<std::size_t> starts;
  for (auto at = source.find("auto polaris"); at != std::string::npos; at = source.find("auto polaris", at + 1)) {
    const auto declared = source.find(" = [", at);
    if (declared != std::string::npos && declared < source.find('\n', at)) {
      starts.push_back(at);
    }
  }
  ASSERT_FALSE(starts.empty());

  const std::string call = "build_session_health_json(";
  std::vector<std::string> builders;
  for (std::size_t index = 0; index < starts.size(); ++index) {
    const auto name_start = starts[index] + std::string_view {"auto "}.size();
    const auto name = source.substr(name_start, source.find(" = [", name_start) - name_start);
    const auto end = index + 1 < starts.size() ? starts[index + 1] : source.size();
    const auto handler = source.substr(starts[index], end - starts[index]);
    const auto first = handler.find(call);
    if (first == std::string::npos) {
      continue;
    }
    SCOPED_TRACE(name);
    builders.push_back(name);
    EXPECT_EQ(handler.find(call, first + 1), std::string::npos);
    const auto want = std::find_if(expected.begin(), expected.end(), [&name](const paired_health_t &entry) {
      return entry.handler == name;
    });
    ASSERT_NE(want, expected.end()) << "a handler this test does not know builds session health";
    const auto arguments = call_arguments(handler, first + call.size());
    ASSERT_EQ(arguments.size(), 6u);
    EXPECT_EQ(arguments[2], want->device + "name");
    EXPECT_EQ(arguments[5], want->generation);
    if (name == "polarisDoctorAction") {
      // The Doctor action reads the device's own timing, which also scopes the action it takes.
      const auto timing = collapse_whitespace(handler).find(
        "const auto timing = stream_stats::get_session_timing(named_cert_p->uuid);"
      );
      EXPECT_NE(timing, std::string::npos);
      EXPECT_LT(timing, collapse_whitespace(handler).find(call));
    }
  }

  std::vector<std::string> expected_builders;
  for (const auto &entry : expected) {
    expected_builders.push_back(entry.handler);
  }
  EXPECT_EQ(builders, expected_builders);
}

TEST(ProcessRuntimeConfigTests, NestedSessionPrepReceivesCredentialAndFailsLaunchClosed) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto terminate_start = source.find("void proc_t::terminate_impl(", execute_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(terminate_start, std::string::npos);
  const auto body = source.substr(execute_start, terminate_start - execute_start);
  const auto credential = body.find("set_child_only_session_env_var(");
  const auto prep_loop = body.find("for (; _app_prep_it != std::end(_app.prep_cmds)");
  ASSERT_NE(credential, std::string::npos);
  ASSERT_NE(prep_loop, std::string::npos);
  EXPECT_LT(credential, prep_loop);
  EXPECT_NE(body.find("critical nested gamescope prep command failed"), std::string::npos);
  // Fails closed and says why: the refusal names the nested gamescope session.
  EXPECT_NE(body.find("return launch_failure::refuse(503, \"gamescope_session_failed\"", prep_loop), std::string::npos);
  const auto app_env_loop = body.find("for (const auto &[key, val] : _app.env_vars)", prep_loop);
  ASSERT_NE(app_env_loop, std::string::npos);
  const auto reserved_filter = body.find("is_reserved_session_env_key(key)", app_env_loop);
  ASSERT_NE(reserved_filter, std::string::npos);
  const auto credential_reassert = body.find("set_child_only_session_env_var(", app_env_loop);
  ASSERT_NE(credential_reassert, std::string::npos);
  const auto credential_reassert_key = body.find(
    "\"POLARIS_SESSION_INSTANCE_ID\"",
    credential_reassert
  );
  ASSERT_NE(credential_reassert_key, std::string::npos);
  EXPECT_LT(app_env_loop, reserved_filter);
  EXPECT_LT(reserved_filter, credential_reassert);
  EXPECT_LT(credential_reassert_key, credential_reassert + 512);
  EXPECT_NE(body.find("platf::unset_env(\"POLARIS_SESSION_INSTANCE_ID\")", app_env_loop), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, ExplicitSessionModeAlwaysNormalizesCompanionState) {
  // Explicit session modes must always normalize companion state. Mirror is
  // derived as a session-scoped desktop_display override, so bypassing
  // apply_selection would preserve a host_virtual_display default and could
  // create or capture the wrong output.
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());

  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto terminate_start = source.find("void proc_t::terminate_impl(", execute_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(terminate_start, std::string::npos);
  const auto body = source.substr(execute_start, terminate_start - execute_start);

  const auto guard_start = body.find("if (!session_mode.empty()");
  const auto apply_start = body.find("stream_display_policy::apply_selection(session_mode", guard_start);
  ASSERT_NE(guard_start, std::string::npos);
  ASSERT_NE(apply_start, std::string::npos);
  const auto guard = body.substr(guard_start, apply_start - guard_start);

  EXPECT_EQ(guard.find("!(launch_session && launch_session->mirror_desktop)"), std::string::npos)
    << "mirror must normalize to the session-scoped desktop_display override";
  EXPECT_NE(
    guard.find("!stream_display_policy::selection_companion_state_matches(session_mode)"),
    std::string::npos
  );
  EXPECT_EQ(guard.find("session_mode != linux_display.stream_mode"), std::string::npos)
    << "same-ID explicit overrides must still normalize companion state";
}

TEST(ProcessRuntimeConfigTests, ExplicitTopologySemanticsPrecedePresetAndOwnLinuxModeDerivation) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());

  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto terminate_start = source.find("void proc_t::terminate_impl(", execute_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(terminate_start, std::string::npos);
  const auto body = source.substr(execute_start, terminate_start - execute_start);

  const auto final_capability_validation = body.find(
    "validate_resolved_launch_profile_for_app(app, launch_session, client_profile)"
  );
  const auto desktop_mirror_semantic = body.find(
    "if (app_desktop_mirror_applies(app, *launch_session))",
    final_capability_validation
  );
  const auto mode_derivation = body.find(
    "resolve_launch_selection_for_app(",
    desktop_mirror_semantic
  );
  const auto mode_binding = body.find("auto session_mode =", mode_derivation);
  const auto mode_apply = body.find(
    "stream_display_policy::apply_selection(session_mode",
    mode_binding
  );
  const auto generation_install = body.find("++_session_generation", mode_apply);
  const auto preset_resolution = body.find(
    "const auto preset_resolution = launch_profile::resolve(preset_request)",
    generation_install
  );
  const auto runtime_derivation = body.find(
    "const bool gamescope_stream_session",
    preset_resolution
  );
  const auto capture_policy = body.find(
    "stream_display_policy::resolve_current(",
    runtime_derivation
  );

  ASSERT_NE(preset_resolution, std::string::npos);
  ASSERT_NE(desktop_mirror_semantic, std::string::npos);
  ASSERT_NE(final_capability_validation, std::string::npos);
  ASSERT_NE(mode_derivation, std::string::npos);
  ASSERT_NE(mode_binding, std::string::npos);
  ASSERT_NE(mode_apply, std::string::npos);
  ASSERT_NE(generation_install, std::string::npos);
  ASSERT_NE(runtime_derivation, std::string::npos);
  ASSERT_NE(capture_policy, std::string::npos);
  EXPECT_EQ(body.find("launch_session->virtual_display = *resolved_optimization.virtual_display"), std::string::npos)
    << "deterministic presets must never carry topology";
  EXPECT_LT(final_capability_validation, desktop_mirror_semantic)
    << "hard app/client topology semantics must be capability-validated before topology application";
  EXPECT_LT(desktop_mirror_semantic, mode_derivation);
  EXPECT_LT(mode_binding, mode_apply);
  EXPECT_LT(mode_apply, generation_install)
    << "an exact topology must be applied or rejected before a process generation is installed";
  EXPECT_LT(generation_install, preset_resolution);
  EXPECT_LT(mode_apply, runtime_derivation)
    << "gamescope/headless decisions must consume the final session mode";
  EXPECT_LT(runtime_derivation, capture_policy);
  EXPECT_EQ(body.find("effective_selection"), std::string::npos)
    << "runtime topology must be re-derived after app semantics instead of reusing a stale pre-preset local";
}

TEST(ProcessRuntimeConfigTests, SessionLifecycleGateOwnsLaunchRaiseAndTeardownWithoutCrossLockingRtsp) {
  const auto header = read_source_file_for_contract("src/process.h");
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto rtsp_source = read_source_file_for_contract("src/rtsp.cpp");
  const auto rtsp_header = read_source_file_for_contract("src/rtsp.h");
  const auto nvhttp = read_source_file_for_contract("src/nvhttp.cpp");
  ASSERT_FALSE(header.empty());
  ASSERT_FALSE(source.empty());
  ASSERT_FALSE(rtsp_source.empty());
  ASSERT_FALSE(rtsp_header.empty());
  ASSERT_FALSE(nvhttp.empty());

  EXPECT_NE(header.find("_session_lifecycle_gate"), std::string::npos);
  EXPECT_NE(header.find("execute_and_raise"), std::string::npos);
  EXPECT_NE(header.find("raise_session_for_admitted_launch"), std::string::npos);
  EXPECT_NE(header.find("capture_launch_generation"), std::string::npos);
  EXPECT_NE(source.find("session_snapshot({}).pending_sessions > 0"), std::string::npos);

  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto execute_end = source.find("int proc_t::running()", execute_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(execute_end, std::string::npos);
  const auto execute_impl = source.substr(execute_start, execute_end - execute_start);
  EXPECT_EQ(source.find("session_count_without_process_lock"), std::string::npos);
  EXPECT_EQ(execute_impl.find("lifecycle_lock.unlock()"), std::string::npos);
  EXPECT_NE(execute_impl.find("no_active_sessions_at_launch"), std::string::npos);
  EXPECT_EQ(execute_impl.find("rtsp_stream::session_count()"), std::string::npos);
  const auto function_source_between = [](const std::string &text, std::string_view begin, std::string_view end) {
    const auto start = text.find(begin);
    if (start == std::string::npos) {
      return std::string {};
    }
    const auto finish = text.find(end, start + begin.size());
    if (finish == std::string::npos) {
      return std::string {};
    }
    return text.substr(start, finish - start);
  };
  const auto begin_stop_body = function_source_between(
    source,
    "bool session_lifecycle_gate_t::begin_stop(",
    "void session_lifecycle_gate_t::finish_stop(bool"
  );
  const auto snapshot_wait = begin_stop_body.find("_state != state_e::snapshotting");
  const auto stop_publish = begin_stop_body.find("_stop_waiting = true");
  ASSERT_NE(snapshot_wait, std::string::npos);
  ASSERT_NE(stop_publish, std::string::npos);
  EXPECT_LT(snapshot_wait, stop_publish);
  const auto resume_body = function_source_between(source, "void proc_t::resume()", "void proc_t::pause(std::uint64_t expected_ending_session_generation)");
  const auto pause_body = function_source_between(source, "void proc_t::pause(std::uint64_t expected_ending_session_generation)", "void proc_t::terminate(");
  const auto report_writer = function_source_between(source, "void proc_t::mark_client_session_report_recorded", "bool proc_t::client_session_report_recorded");
  const auto report_reader = function_source_between(source, "bool proc_t::client_session_report_recorded", "bool proc_t::session_display_mode_is_explicit");
  const auto display_reader = function_source_between(source, "bool proc_t::session_display_mode_is_explicit", "bool proc_t::current_app_has_mangohud");
  const auto mangohud_reader = function_source_between(source, "bool proc_t::current_app_has_mangohud", "void proc_t::set_app_mangohud_configured");
  EXPECT_NE(resume_body.find("session_lifecycle_sync()"), std::string::npos);
  EXPECT_NE(pause_body.find("session_lifecycle_sync()"), std::string::npos);
  EXPECT_NE(report_writer.find("session_lifecycle_sync()"), std::string::npos);
  EXPECT_NE(report_reader.find("session_lifecycle_sync()"), std::string::npos);
  EXPECT_NE(display_reader.find("session_lifecycle_sync()"), std::string::npos);
  EXPECT_NE(mangohud_reader.find("session_lifecycle_sync()"), std::string::npos);
  const auto guarded_reader = [&](std::string_view begin, std::string_view end) {
    const auto body = function_source_between(source, begin, end);
    EXPECT_FALSE(body.empty());
    const auto sync = body.find("auto &sync = session_lifecycle_sync()");
    const auto lock = body.find("std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex)");
    ASSERT_NE(sync, std::string::npos);
    ASSERT_NE(lock, std::string::npos);
    EXPECT_LT(sync, lock);
  };
  guarded_reader("void proc_t::resume()", "void proc_t::pause(std::uint64_t expected_ending_session_generation)");
  guarded_reader("void proc_t::mark_client_session_report_recorded", "bool proc_t::client_session_report_recorded");
  guarded_reader("bool proc_t::client_session_report_recorded", "bool proc_t::session_display_mode_is_explicit");
  guarded_reader("bool proc_t::session_display_mode_is_explicit", "bool proc_t::current_app_has_mangohud");
  guarded_reader("bool proc_t::current_app_has_mangohud", "void proc_t::set_app_mangohud_configured");
  guarded_reader("void proc_t::set_app_mangohud_configured", "void proc_t::set_app_steam_launch_mode_configured");
  guarded_reader("void proc_t::set_app_steam_launch_mode_configured", "proc_t::session_lifecycle_sync_t &proc_t::session_lifecycle_sync");
  guarded_reader("std::string proc_t::get_last_run_app_name", "std::string proc_t::get_running_app_uuid");
  guarded_reader("std::string proc_t::get_running_app_uuid", "std::string proc_t::get_session_token");
  guarded_reader("std::string proc_t::get_session_token", "std::string proc_t::get_session_owner_unique_id");
  guarded_reader("std::string proc_t::get_session_owner_unique_id", "std::string proc_t::get_session_owner_device_name");
  guarded_reader("std::string proc_t::get_session_owner_device_name", "bool proc_t::is_session_owner");
  guarded_reader("bool proc_t::is_session_owner", "bool proc_t::session_uses_virtual_display");
  guarded_reader("bool proc_t::session_uses_virtual_display", "bool proc_t::session_allows_client_commands");
  guarded_reader("bool proc_t::session_allows_client_commands", "void proc_t::mark_client_session_report_recorded");
  EXPECT_NE(pause_body.find("std::unique_lock<std::recursive_mutex> lifecycle_lock(sync.mutex)"), std::string::npos);

  const auto status_snapshot = function_source_between(
    source,
    "session_status_view_t proc_t::get_session_status_view(",
    "session_stop_snapshot_t proc_t::get_session_stop_snapshot("
  );
  const auto snapshot_guard = function_source_between(
    source,
    "session_snapshot_guard_t::session_snapshot_guard_t(session_lifecycle_gate_t &gate)",
    "session_snapshot_guard_t::session_snapshot_guard_t(session_snapshot_guard_t &&other)"
  );
  const auto status_claim = status_snapshot.find("session_snapshot_guard_t::try_acquire");
  const auto status_latch = status_snapshot.find("const bool stop_observed = !guard.owns_snapshot()");
  const auto status_rtsp = status_snapshot.find("rtsp_stream::session_snapshot(unique_id)");
  const auto status_sync = status_snapshot.find("session_lifecycle_sync()");
  ASSERT_NE(status_claim, std::string::npos);
  ASSERT_NE(status_latch, std::string::npos);
  ASSERT_NE(status_rtsp, std::string::npos);
  ASSERT_NE(status_sync, std::string::npos);
  EXPECT_LT(status_claim, status_latch);
  EXPECT_LT(status_latch, status_rtsp);
  EXPECT_LT(status_rtsp, status_sync);
  EXPECT_NE(status_snapshot.find("rtsp_snapshot,\n      stop_observed"), std::string::npos);
  EXPECT_EQ(status_snapshot.find("stop_in_progress()"), std::string::npos);
  EXPECT_NE(snapshot_guard.find("begin_snapshot()"), std::string::npos);
  EXPECT_NE(snapshot_guard.find("finish_snapshot()"), std::string::npos);
  EXPECT_NE(header.find("session_snapshot_guard_t guard;"), std::string::npos);
  EXPECT_NE(status_snapshot.find("snapshot.viewer_count = rtsp_snapshot.viewer_count"), std::string::npos);
  EXPECT_NE(status_snapshot.find("snapshot.mirror_desktop = _launch_session && _launch_session->mirror_desktop"), std::string::npos);
  EXPECT_NE(status_snapshot.find("snapshot.force_private_after_desktop_steam_shutdown"), std::string::npos);
  const auto stop_snapshot_locked = function_source_between(
    source,
    "session_stop_snapshot_t proc_t::get_session_stop_snapshot_locked(",
    "session_status_view_t proc_t::get_session_status_view("
  );
  EXPECT_NE(stop_snapshot_locked.find("session_stop_token_matches("), std::string::npos);
  EXPECT_NE(stop_snapshot_locked.find("snapshot.stop_in_progress = stop_in_progress"), std::string::npos);
  EXPECT_EQ(stop_snapshot_locked.find("_session_lifecycle_gate->stop_in_progress()"), std::string::npos);
  const auto rtsp_snapshot_body = function_source_between(
    rtsp_source,
    "session_snapshot_t session_snapshot(const std::string_view& uuid)",
    "std::list<std::string>"
  );
  EXPECT_NE(rtsp_snapshot_body.find("accumulate_session_snapshot("), std::string::npos);
  EXPECT_NE(rtsp_snapshot_body.find("pending->is_pending_or_handoff()"), std::string::npos);
  EXPECT_NE(rtsp_snapshot_body.find("stream::session::state(*slot) == stream::session::state_e::STOPPING"), std::string::npos);
  EXPECT_EQ(rtsp_snapshot_body.find("break;"), std::string::npos);
  const auto rtsp_clear_body = function_source_between(
    rtsp_source,
    "void clear(bool all = true,",
    "void terminate_owned_host_sessions("
  );
  const auto clear_lock = rtsp_clear_body.find("_session_slots.lock()");
  const auto clear_unlock = rtsp_clear_body.find("}\n#ifdef POLARIS_TESTS", clear_lock);
  const auto clear_join = rtsp_clear_body.find("stream::session::join", clear_unlock);
  ASSERT_NE(clear_lock, std::string::npos);
  ASSERT_NE(clear_unlock, std::string::npos);
  ASSERT_NE(clear_join, std::string::npos);
  EXPECT_LT(clear_lock, clear_unlock);
  EXPECT_LT(clear_unlock, clear_join);
  const auto rtsp_server_instance = rtsp_source.find("rtsp_server_t server {}");
  const auto public_rtsp_snapshot_start = rtsp_source.find(
    "session_snapshot_t session_snapshot(const std::string_view& uuid)",
    rtsp_server_instance
  );
  const auto public_rtsp_snapshot_end = rtsp_source.find("#ifdef POLARIS_TESTS", public_rtsp_snapshot_start);
  ASSERT_NE(rtsp_server_instance, std::string::npos);
  ASSERT_NE(public_rtsp_snapshot_start, std::string::npos);
  ASSERT_NE(public_rtsp_snapshot_end, std::string::npos);
  const auto public_rtsp_snapshot = rtsp_source.substr(
    public_rtsp_snapshot_start,
    public_rtsp_snapshot_end - public_rtsp_snapshot_start
  );
  EXPECT_EQ(public_rtsp_snapshot.find("server.clear(false)"), std::string::npos);
  EXPECT_NE(status_snapshot.find("stop_observed"), std::string::npos);

  const auto stop_snapshot_adapter = function_source_between(
    source,
    "session_stop_snapshot_t proc_t::get_session_stop_snapshot(",
    "session_stop_result_t proc_t::request_session_shutdown("
  );
  EXPECT_NE(stop_snapshot_adapter.find("get_session_status_view(unique_id, can_launch)"), std::string::npos);
  EXPECT_EQ(execute_impl.find("terminate();"), std::string::npos);

  const auto stop_start = source.find("proc_t::request_session_shutdown(");
  const auto stop_end = source.find("bool proc_t::session_shutdown_requested()", stop_start);
  ASSERT_NE(stop_start, std::string::npos);
  ASSERT_NE(stop_end, std::string::npos);
  const auto stop_impl = source.substr(stop_start, stop_end - stop_start);
  const auto claim = stop_impl.find("begin_stop(");
  const auto authorization = stop_impl.find("get_session_stop_snapshot_locked(");
  const auto rtsp_snapshot = stop_impl.find("rtsp_stream::session_snapshot(unique_id)", claim);
  const auto rtsp_terminate = stop_impl.find("rtsp_stream::terminate_sessions()");
  const auto process_terminate = stop_impl.find("terminate_impl(");
  const auto stop_commit = stop_impl.find("finish_stop(true, &owned.sync->native_end_ticket");
  const auto release = stop_impl.find("owned.owns_gate = false", stop_commit);
  ASSERT_NE(claim, std::string::npos);
  ASSERT_NE(authorization, std::string::npos);
  EXPECT_LT(authorization, claim);
  ASSERT_NE(rtsp_snapshot, std::string::npos);
  ASSERT_NE(rtsp_terminate, std::string::npos);
  ASSERT_NE(process_terminate, std::string::npos);
  ASSERT_NE(stop_commit, std::string::npos);
  ASSERT_NE(release, std::string::npos);
  EXPECT_LT(claim, rtsp_snapshot);
  EXPECT_LT(rtsp_snapshot, rtsp_terminate);
  EXPECT_LT(rtsp_terminate, process_terminate);
  EXPECT_LT(process_terminate, stop_commit);
  EXPECT_LT(stop_commit, release);
  EXPECT_NE(stop_impl.find("owned.owns_gate = true"), std::string::npos);
  const auto ticket_state = function_source_between(source,
    "struct proc_t::session_shutdown_ticket_t::state_t", "proc_t::session_shutdown_ticket_t::session_shutdown_ticket_t(");
  EXPECT_NE(ticket_state.find("bool owns_gate = false"), std::string::npos);
  EXPECT_NE(ticket_state.find("bool consumed = false"), std::string::npos);

  const auto lifecycle_handoff = function_source_between(
    source,
    "bool session_lifecycle_gate_t::transition_launch_to_stop()",
    "void session_lifecycle_gate_t::begin_snapshot()"
  );
  EXPECT_NE(header.find("bool _launch_to_stop_handoff = false"), std::string::npos);
  EXPECT_NE(header.find("bool _last_stop_committed = false"), std::string::npos);
  EXPECT_NE(header.find("void finish_stop(bool committed = true,"), std::string::npos);
  EXPECT_NE(lifecycle_handoff.find("_launch_to_stop_handoff = true"), std::string::npos);
  EXPECT_NE(lifecycle_handoff.find("if (_last_stop_committed)"), std::string::npos);
  EXPECT_NE(lifecycle_handoff.find("_state = state_e::stopping"), std::string::npos);
  EXPECT_NE(lifecycle_handoff.find("return true"), std::string::npos);

  for (const auto &body : {
         function_source_between(source, "void session_lifecycle_gate_t::begin_launch(", "std::optional<std::uint64_t> session_lifecycle_gate_t::capture_launch_generation"),
         function_source_between(source, "std::optional<std::uint64_t> session_lifecycle_gate_t::capture_launch_generation", "bool session_lifecycle_gate_t::try_begin_rtsp_launch()"),
         function_source_between(source, "bool session_lifecycle_gate_t::try_begin_rtsp_launch()", "bool session_lifecycle_gate_t::try_begin_rtsp_launch(\n"),
         function_source_between(source, "void session_lifecycle_gate_t::begin_snapshot()", "void session_lifecycle_gate_t::finish_snapshot()")
       }) {
    EXPECT_NE(body.find("_launch_to_stop_handoff"), std::string::npos);
  }
  const auto ticket_release = function_source_between(source,
    "proc_t::session_shutdown_ticket_t::~session_shutdown_ticket_t()", "bool proc_t::session_shutdown_ticket_t::publish_native_end()");
  const auto pending_release = ticket_release.find("_state->pending_cancel.reset()");
  const auto gate_release = ticket_release.find("_state->gate->finish_stop(false, &_state->sync->native_end_ticket, _state.get())");
  ASSERT_NE(pending_release, std::string::npos);
  ASSERT_NE(gate_release, std::string::npos);
  EXPECT_LT(pending_release, gate_release);
  EXPECT_NE(ticket_release.find("if (_state->owns_gate)"), std::string::npos);

  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  const auto terminate_end = source.find("bool proc_t::reload_configuration_from_file", terminate_start);
  ASSERT_NE(terminate_start, std::string::npos);
  ASSERT_NE(terminate_end, std::string::npos);
  const auto terminate_impl = source.substr(terminate_start, terminate_end - terminate_start);
  EXPECT_EQ(terminate_impl.find("finish_stop()"), std::string::npos);
  EXPECT_EQ(terminate_impl.find("_session_shutdown_requested"), std::string::npos);

  const auto launch_start = nvhttp.find("void launch(bool &host_audio");
  const auto resume_start = nvhttp.find("void resume(bool &host_audio", launch_start);
  const auto resume_end = nvhttp.find("void cancel(", resume_start);
  ASSERT_NE(launch_start, std::string::npos);
  ASSERT_NE(resume_start, std::string::npos);
  ASSERT_NE(resume_end, std::string::npos);
  const auto launch_handler = nvhttp.substr(launch_start, resume_start - launch_start);
  const auto resume_handler = nvhttp.substr(resume_start, resume_end - resume_start);

  const auto launch_generation = launch_handler.find("capture_session_launch_generation()");
  const auto launch_admission = launch_handler.find("try_begin_session_launch(*launch_generation)");
  const auto launch_running = launch_handler.find("proc::proc.running()");
  ASSERT_NE(launch_generation, std::string::npos);
  ASSERT_NE(launch_admission, std::string::npos);
  ASSERT_NE(launch_running, std::string::npos);
  EXPECT_LT(launch_generation, launch_admission);
  EXPECT_LT(launch_admission, launch_running);
  const auto launch_rejection = launch_handler.substr(launch_admission, launch_running - launch_admission);
  EXPECT_NE(launch_rejection.find("status_code\", 409"), std::string::npos);
  EXPECT_NE(launch_rejection.find("return;"), std::string::npos);

  const auto resume_generation = resume_handler.find("capture_session_launch_generation()");
  const auto resume_admission = resume_handler.find("try_begin_session_launch(*launch_generation)");
  const auto resume_running = resume_handler.find("proc::proc.running()");
  ASSERT_NE(resume_generation, std::string::npos);
  ASSERT_NE(resume_admission, std::string::npos);
  ASSERT_NE(resume_running, std::string::npos);
  EXPECT_LT(resume_generation, resume_admission);
  EXPECT_LT(resume_admission, resume_running);
  const auto resume_rejection = resume_handler.substr(resume_admission, resume_running - resume_admission);
  EXPECT_NE(resume_rejection.find("status_code\", 409"), std::string::npos);
  EXPECT_NE(resume_rejection.find("return;"), std::string::npos);

  const auto count_occurrences = [](const std::string &text, std::string_view needle) {
    std::size_t count = 0;
    for (auto pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + needle.size())) {
      ++count;
    }
    return count;
  };
  EXPECT_EQ(count_occurrences(launch_handler, "finish_session_launch()"), 1);
  EXPECT_EQ(count_occurrences(resume_handler, "finish_session_launch()"), 1);
  EXPECT_NE(launch_handler.find("terminate_from_admitted_launch()"), std::string::npos);

  EXPECT_EQ(launch_handler.find("rtsp_stream::launch_session_raise("), std::string::npos);
  EXPECT_NE(
    launch_handler.find("launch_input_only_and_raise(launch_session)"),
    std::string::npos
  );
  EXPECT_NE(
    launch_handler.find("execute_and_raise(admitted_app, launch_session, [&]()"),
    std::string::npos
  );
  EXPECT_NE(
    launch_handler.find("raise_session_for_admitted_launch(launch_session)"),
    std::string::npos
  );
  const auto launch_gate = launch_handler.find("raise_session_for_admitted_launch(");
  const auto launch_raise_guard = launch_handler.find("if (publish_error)");
  const auto launch_success = launch_handler.rfind("tree.put(\"root.<xmlattr>.status_code\", 200)");
  ASSERT_NE(launch_raise_guard, std::string::npos);
  EXPECT_NE(launch_handler.substr(launch_raise_guard, launch_success - launch_raise_guard).find("status_code\", publish_error"), std::string::npos);
  EXPECT_LT(launch_gate, launch_success);

  EXPECT_EQ(resume_handler.find("rtsp_stream::launch_session_raise("), std::string::npos);
  EXPECT_NE(
    resume_handler.find("raise_session_for_admitted_launch(launch_session)"),
    std::string::npos
  );
  const auto resume_gate = resume_handler.find("raise_session_for_admitted_launch(");
  const auto resume_raise_guard = resume_handler.find("if (const auto publish_error = publish_authorized_launch(");
  const auto resume_success = resume_handler.find("tree.put(\"root.<xmlattr>.status_code\", 200)");
  ASSERT_NE(resume_raise_guard, std::string::npos);
  EXPECT_NE(resume_handler.substr(resume_raise_guard, resume_success - resume_raise_guard).find("status_code\", publish_error"), std::string::npos);
  EXPECT_LT(resume_gate, resume_success);

  const auto rtsp = read_source_file_for_contract("src/rtsp.cpp");
  ASSERT_FALSE(rtsp.empty());
  EXPECT_NE(rtsp.find("snapshot.pending_sessions = 1"), std::string::npos);
  EXPECT_NE(rtsp.find("server.cancel_pending_session()"), std::string::npos);
  const auto handoff_start = rtsp.find("insert_start_result_e insert_and_start_if_not_cancelled(");
  const auto handoff_end = rtsp.find("void iterate()", handoff_start);
  ASSERT_NE(handoff_start, std::string::npos);
  ASSERT_NE(handoff_end, std::string::npos);
  const auto handoff = rtsp.substr(handoff_start, handoff_end - handoff_start);
  const auto handoff_claim = handoff.find("try_begin_setup_handoff()");
  const auto handoff_lock = handoff.find("_session_slots.lock()");
  const auto handoff_insert = handoff.find("_session_slots->emplace(session)");
  const auto handoff_commit = handoff.find("commit_setup_start()");
  const auto handoff_start_stream = handoff.find("stream::session::start(*session, remote_address)");
  ASSERT_NE(handoff_claim, std::string::npos);
  ASSERT_NE(handoff_lock, std::string::npos);
  ASSERT_NE(handoff_insert, std::string::npos);
  ASSERT_NE(handoff_commit, std::string::npos);
  ASSERT_NE(handoff_start_stream, std::string::npos);
  EXPECT_LT(handoff_claim, handoff_lock);
  EXPECT_LT(handoff_lock, handoff_insert);
  EXPECT_LT(handoff_insert, handoff_commit);
  EXPECT_LT(handoff_commit, handoff_start_stream);
  EXPECT_EQ(handoff.find("_launch_timer_mutex"), std::string::npos);
  EXPECT_NE(rtsp.find("insert_and_start_if_not_cancelled(stream_session, session"), std::string::npos);
  EXPECT_NE(rtsp.find("pending->cancel_for_timeout()"), std::string::npos);
  EXPECT_NE(rtsp_header.find("expected == setup_state_e::pending || expected == setup_state_e::handoff"), std::string::npos);
  EXPECT_NE(rtsp.find("_raised_timer_generation"), std::string::npos);
  EXPECT_NE(rtsp.find("std::mutex _launch_timer_mutex"), std::string::npos);
  EXPECT_NE(rtsp.find("std::lock_guard timer_lock(_launch_timer_mutex)"), std::string::npos);
  EXPECT_NE(rtsp.find("launch_event.pop_if("), std::string::npos);
  const auto cancel_pending_start = rtsp.find("void cancel_pending_session()");
  const auto cancel_pending_end = rtsp.find("/**", cancel_pending_start);
  ASSERT_NE(cancel_pending_start, std::string::npos);
  ASSERT_NE(cancel_pending_end, std::string::npos);
  const auto cancel_pending = rtsp.substr(cancel_pending_start, cancel_pending_end - cancel_pending_start);
  EXPECT_NE(cancel_pending.find("std::lock_guard timer_lock(_launch_timer_mutex)"), std::string::npos);
  EXPECT_NE(cancel_pending.find("raised_timer.cancel()"), std::string::npos);
  EXPECT_NE(cancel_pending.find("++_raised_timer_generation"), std::string::npos);
  const auto timer_callback_start = rtsp.find("raised_timer.async_wait(");
  const auto timer_callback_end = rtsp.find("return true;", timer_callback_start);
  ASSERT_NE(timer_callback_start, std::string::npos);
  ASSERT_NE(timer_callback_end, std::string::npos);
  const auto timer_callback = rtsp.substr(timer_callback_start, timer_callback_end - timer_callback_start);
  EXPECT_NE(timer_callback.find("expire_pending_launch(launch_session_id, timer_generation)"), std::string::npos);
  EXPECT_NE(timer_callback.find("request_abandoned_desktop_takeover_teardown"), std::string::npos);
  EXPECT_NE(timer_callback.find("launch_session_token"), std::string::npos);
  const auto timer_expiry_start = rtsp.find("bool expire_pending_launch(");
  const auto timer_expiry_end = rtsp.find("std::uint64_t launch_timer_generation()", timer_expiry_start);
  ASSERT_NE(timer_expiry_start, std::string::npos);
  ASSERT_NE(timer_expiry_end, std::string::npos);
  const auto timer_expiry = rtsp.substr(timer_expiry_start, timer_expiry_end - timer_expiry_start);
  EXPECT_NE(timer_expiry.find("std::lock_guard timer_lock(_launch_timer_mutex)"), std::string::npos);
  EXPECT_NE(timer_expiry.find("_raised_timer_generation.load() != timer_generation"), std::string::npos);
  EXPECT_NE(timer_expiry.find("launch_event.pop_if("), std::string::npos);
  EXPECT_NE(source.find("rtsp_snapshot.active_sessions + rtsp_snapshot.pending_sessions"), std::string::npos);

  const auto takeover_cleanup_start = source.find("bool proc_t::terminate_abandoned_desktop_takeover(");
  const auto takeover_cleanup_end = source.find("void proc_t::terminate_from_admitted_launch()", takeover_cleanup_start);
  ASSERT_NE(takeover_cleanup_start, std::string::npos);
  ASSERT_NE(takeover_cleanup_end, std::string::npos);
  const auto takeover_cleanup = source.substr(
    takeover_cleanup_start,
    takeover_cleanup_end - takeover_cleanup_start
  );
  EXPECT_NE(takeover_cleanup.find("terminate_if("), std::string::npos);
  EXPECT_NE(takeover_cleanup.find("rtsp_stream::session_snapshot({})"), std::string::npos);
  EXPECT_NE(takeover_cleanup.find("rtsp_snapshot.active_sessions == 0"), std::string::npos);
  EXPECT_NE(takeover_cleanup.find("rtsp_snapshot.pending_sessions == 0"), std::string::npos);
  EXPECT_NE(takeover_cleanup.find("crypto::constant_time_equals("), std::string::npos);
  EXPECT_NE(takeover_cleanup.find("stream_display_policy::k_desktop_takeover"), std::string::npos);

  const auto setup_failure_start = rtsp.find("if (start_result == rtsp_server_t::insert_start_result_e::failed)");
  const auto setup_failure_end = rtsp.find("respond(sock, session, &option, 500", setup_failure_start);
  ASSERT_NE(setup_failure_start, std::string::npos);
  ASSERT_NE(setup_failure_end, std::string::npos);
  const auto setup_failure = rtsp.substr(setup_failure_start, setup_failure_end - setup_failure_start);
  EXPECT_NE(setup_failure.find("launch_session_finish("), std::string::npos);
  EXPECT_NE(
    setup_failure.find("session.lifecycle_generation.value_or(0)"),
    std::string::npos
  );
  EXPECT_NE(setup_failure.find("request_abandoned_desktop_takeover_teardown"), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, TheAnnounceAv1RefusalLogsWhatTookAv1Away) {
  // #635: the client picks AV1 at ANNOUNCE, after the launch, so the
  // launch cannot refuse it by name, and the log line is the only place that says why. It logs the
  // sentence video::av1_announce_refusal() builds, not the fixed line it used to.
  const auto source = read_source_file_for_contract("src/rtsp.cpp");
  ASSERT_FALSE(source.empty());
  const auto at = source.find("config.monitor.videoFormat == 2 && video::active_av1_mode == 1");
  ASSERT_NE(at, std::string::npos);
  const auto body = source.substr(at, source.find("respond(sock, session, &option, 400", at) - at);
  EXPECT_NE(body.find("video::av1_announce_refusal(::config::video.av1_mode, video::active_encoder_selection_info())"),
            std::string::npos)
    << body;
  EXPECT_EQ(body.find("AV1 is disabled, yet the client requested AV1"), std::string::npos) << body;
}

TEST(ProcessRuntimeConfigTests, AnHdrLaunchItsEncoderCannotServeIsRefusedForHdrAndNotPushedThrough) {
  using proc::launch_probe_outcome;
  using proc::launch_probe_outcome_e;
  // A probe that passed and serves the session goes on, whatever else is true.
  EXPECT_EQ(launch_probe_outcome(true, false, true, true), launch_probe_outcome_e::proceed);

  // Vulkan Video on AMD Gamescope Stream offers no HDR by policy. An HDR launch that reached it was
  // refused as "No video encoder could start" and, with ignore_encoder_probe_failure, went on into a
  // stream that rebuilt its refused session forever and never showed a frame.
  EXPECT_EQ(launch_probe_outcome(false, true, true, false), launch_probe_outcome_e::refuse_hdr);
  EXPECT_EQ(launch_probe_outcome(false, true, true, true), launch_probe_outcome_e::refuse_hdr);

  // Any other encoder short of HDR is refused for HDR too, and ignore_encoder_probe_failure keeps
  // its meaning there, where a configured 8-bit HEVC mode can still leave an HDR stream to start.
  EXPECT_EQ(launch_probe_outcome(false, true, false, false), launch_probe_outcome_e::refuse_hdr);
  EXPECT_EQ(launch_probe_outcome(false, true, false, true), launch_probe_outcome_e::continue_despite_failure);

  // A probe that failed is what encoder_probe_failed has always said.
  EXPECT_EQ(launch_probe_outcome(false, false, false, false), launch_probe_outcome_e::refuse_no_encoder);
  EXPECT_EQ(launch_probe_outcome(false, false, true, false), launch_probe_outcome_e::refuse_no_encoder);
  EXPECT_EQ(launch_probe_outcome(false, false, false, true), launch_probe_outcome_e::continue_despite_failure);

  // Both launch probes, the desktop one and the private compositor one, decide through it.
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  std::size_t sites = 0;
  for (auto at = source.find("switch (launch_probe_outcome("); at != std::string::npos;
       at = source.find("switch (launch_probe_outcome(", at + 1)) {
    ++sites;
    const auto body = source.substr(at, source.find("video::note_launch_refused_by_probe(", at) - at);
    // The launch's own encoder choice decides whose Vulkan Video the refusal names.
    EXPECT_NE(body.find("video::note_launch_refused_for_hdr(strict_session_encoder);"), std::string::npos) << body;
    EXPECT_NE(body.find("session_hdr_unservable"), std::string::npos) << body;
  }
  EXPECT_EQ(sites, 2u);
}

TEST(ProcessRuntimeConfigTests, EveryRequestThatAdvertisesCodecsRefreshesTheAutoPlanFirst) {
  // serverinfo, the app lists, /optimize and /launch advertise codecs through
  // advertised_codec_support_for_http(), and the refresh there is what keeps them on the encoder the
  // next launch gets. The refresh tests call it directly, so deleting this call passed every test. It
  // runs after the Game Mode check, one of the things that moves the plan, and before the deferred
  // cage probe, which runs in the same request once the refresh has dropped an encoder another plan
  // probed.
  const auto source = read_source_file_for_contract("src/nvhttp.cpp");
  ASSERT_FALSE(source.empty());
  const auto start = source.find("video::codec_capability_state_t advertised_codec_support_for_http(");
  ASSERT_NE(start, std::string::npos);
  const auto end = source.find("return video::advertised_codec_capability_state();", start);
  ASSERT_NE(end, std::string::npos);
  const auto body = source.substr(start, end - start);
  const auto reconcile = body.find("reconcile_game_mode_host();");
  const auto stream_active = body.find("rtsp_stream::session_count() > 0 || proc::proc.running() > 0");
  const auto refresh = body.find("video::refresh_advertised_codecs_for_auto_plan(stream_active);");
  const auto prime = body.find("prime_deferred_headless_codec_capabilities();");
  ASSERT_NE(reconcile, std::string::npos) << body;
  ASSERT_NE(stream_active, std::string::npos) << body;
  ASSERT_NE(refresh, std::string::npos) << body;
  ASSERT_NE(prime, std::string::npos) << body;
  EXPECT_LT(reconcile, refresh) << body;
  EXPECT_LT(stream_active, refresh) << body;
  EXPECT_LT(refresh, prime) << body;

  std::size_t requests = 0;
  for (auto at = source.find("advertised_codec_support_for_http(true)"); at != std::string::npos;
       at = source.find("advertised_codec_support_for_http(true)", at + 1)) {
    ++requests;
  }
  EXPECT_GE(requests, 4u);
  EXPECT_NE(source.find("advertised_codec_support_for_http(std::is_same_v<PolarisHTTPS, T>)"), std::string::npos);
}

#ifdef __linux__
TEST(ProcessRuntimeConfigTests, DeferredCageProbeRecoversWhenNovaLaunchAlreadyCountsASession) {
  EXPECT_TRUE(proc::should_reprobe_deferred_cage_encoder_for_tests(true, true, false));
  EXPECT_TRUE(proc::should_reprobe_deferred_cage_encoder_for_tests(true, false, false));
  EXPECT_FALSE(proc::should_reprobe_deferred_cage_encoder_for_tests(true, false, true));
  EXPECT_FALSE(proc::should_reprobe_deferred_cage_encoder_for_tests(false, true, false));

  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  const auto reprobe_start = source.find("auto reprobe_encoders_for_cage = [&]");
  const auto cage_socket = source.find("const auto cage_socket", reprobe_start);
  ASSERT_NE(reprobe_start, std::string::npos);
  ASSERT_NE(cage_socket, std::string::npos);
  const auto reprobe_guard = source.substr(reprobe_start, cage_socket - reprobe_start);
  EXPECT_NE(reprobe_guard.find("should_reprobe_deferred_cage_encoder("), std::string::npos);
  EXPECT_NE(reprobe_guard.find("!video::active_encoder_name().empty()"), std::string::npos);
}
#endif

TEST(ProcessRuntimeConfigTests, RefreshPreservesLifecycleSynchronizationObjects) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto refresh_start = source.find("void refresh(const std::string &file_name, bool needs_terminate)");
  const auto refresh_end = source.find("}  // namespace proc", refresh_start);
  ASSERT_NE(refresh_start, std::string::npos);
  ASSERT_NE(refresh_end, std::string::npos);
  const auto refresh_body = source.substr(refresh_start, refresh_end - refresh_start);
  EXPECT_NE(refresh_body.find("proc.reload_configuration_from_file(file_name)"), std::string::npos);
  EXPECT_EQ(refresh_body.find("proc = std::move(*proc_opt)"), std::string::npos);

  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  const auto terminate_end = source.find("bool proc_t::reload_configuration_from_file", terminate_start);
  ASSERT_NE(terminate_start, std::string::npos);
  ASSERT_NE(terminate_end, std::string::npos);
  const auto terminate_body = source.substr(terminate_start, terminate_end - terminate_start);
  EXPECT_NE(terminate_body.find("reload_configuration_from_file(config::stream.file_apps)"), std::string::npos);
  EXPECT_EQ(terminate_body.find("refresh(config::stream.file_apps, false)"), std::string::npos);

  const auto reload_start = source.find("void proc_t::reload_configuration(proc_t &&parsed)");
  const auto reload_end = source.find("#if defined(POLARIS_TESTS)", reload_start);
  ASSERT_NE(reload_start, std::string::npos);
  ASSERT_NE(reload_end, std::string::npos);
  const auto reload_body = source.substr(reload_start, reload_end - reload_start);
  EXPECT_NE(reload_body.find("std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex)"), std::string::npos);
  EXPECT_NE(reload_body.find("_env = std::move(parsed._env)"), std::string::npos);
  EXPECT_NE(reload_body.find("_apps = std::move(parsed._apps)"), std::string::npos);
  EXPECT_EQ(reload_body.find("_session_lifecycle_gate"), std::string::npos);
  EXPECT_EQ(reload_body.find("_session_lifecycle_sync"), std::string::npos);

  const auto get_apps_start = source.find("std::vector<ctx_t> proc_t::get_apps(const library_catalog::state &catalog) const");
  const auto get_apps_end = source.find("std::optional<ctx_t> proc_t::published_app_for_asset", get_apps_start);
  ASSERT_NE(get_apps_start, std::string::npos);
  ASSERT_NE(get_apps_end, std::string::npos);
  const auto get_apps_body = source.substr(get_apps_start, get_apps_end - get_apps_start);
  EXPECT_NE(get_apps_body.find("std::lock_guard<std::recursive_mutex> lifecycle_lock(sync.mutex)"), std::string::npos);

  // Hiding an entry changes the published copy. The saved entry is available again after Undo.
  proc::ctx_t game {};
  game.uuid = "cc3ab806-6e7d-4f7e-8eeb-3118ae2c30f6";
  game.id = "101";
  game.name = "Two Editions";
  auto namesake = game;
  namesake.id = "204";
  namesake.uuid = "73d988c1-399d-4baf-b834-67c219a1a728";
  proc::proc_t subject {boost::process::v1::environment {}, {game, namesake}};
  library_catalog::state catalog;
  catalog.hidden["steam"].insert(game.uuid);
  ASSERT_EQ(subject.get_apps(catalog).size(), 1u);
  EXPECT_FALSE(subject.published_app_for_asset(game.id, catalog));
  EXPECT_FALSE(subject.published_app_for_asset(game.name, catalog));
  EXPECT_FALSE(subject.published_app_for_asset("0", catalog));
  const auto other = subject.published_app_for_asset(namesake.id, catalog);
  ASSERT_TRUE(other);
  EXPECT_EQ(other->uuid, namesake.uuid);
  catalog.hidden.clear();
  const auto restored = subject.get_apps(catalog);
  ASSERT_EQ(restored.size(), 2u);
  EXPECT_EQ(restored.front().uuid, game.uuid);
  const auto poster = subject.published_app_for_asset(game.id, catalog);
  ASSERT_TRUE(poster);
  EXPECT_EQ(poster->uuid, game.uuid);
}

TEST(ProcessRuntimeConfigTests, CatalogTitleMatchesFollowThePublishedEntryKindAfterReload) {
  proc::ctx_t game {};
  game.uuid = "3256bf60-7824-47f8-a0e7-d72a20d00730";
  game.name = "Player Shelf";
  game.cmd = "game";
  proc::ctx_t desktop {};
  desktop.uuid = "466b1f44-c3f3-47ef-910a-86b9f6a1eac3";
  desktop.name = game.name;
  proc::proc_t subject {boost::process::v1::environment {}, {game, desktop}};

  const auto before = subject.library_artwork_index();
  ASSERT_TRUE(before);
  EXPECT_FALSE(before->at(game.uuid).utility);
  EXPECT_TRUE(before->at(desktop.uuid).utility);

  game.desktop_mirror = true;
  desktop.cmd = "launcher";
  subject.reload_configuration({boost::process::v1::environment {}, {game, desktop}});
  const auto after = subject.library_artwork_index();
  ASSERT_TRUE(after);
  EXPECT_TRUE(after->at(game.uuid).utility);
  EXPECT_FALSE(after->at(desktop.uuid).utility);
  EXPECT_FALSE(before->at(game.uuid).utility);
}

TEST(ProcessRuntimeConfigTests, MissionControlPolicyDoesNotUseDeviceDbBitrateWhenAutoQualityOffAndClientBitrateUnknown) {
  auto_quality_guard_t guard;
  ai_optimizer::set_enabled(false);
  adaptive_bitrate::set_enabled(false);

  crypto::named_cert_t client {};
  client.name = "Steam Deck OLED";
  client.uuid = "issue-147-client";

  stream_stats::stats_t stats {};
  stats.width = 1280;
  stats.height = 800;
  stats.requested_client_fps = 90.0;
  stats.codec = "hevc";

  const auto policy = nvhttp::build_stream_policy_json_for_tests(
    client,
    stats,
    nlohmann::json::object()
  );

  EXPECT_EQ(policy.value("target_bitrate_kbps", -1), 0);
  EXPECT_EQ(policy.value("target_bitrate_source", std::string {}), "client_request");
}


TEST(ProcessRuntimeConfigTests, StreamPolicySurfacesHdrDowngradeEffectiveMode) {
  crypto::named_cert_t client {};
  client.name = "Nova Client";

  stream_stats::stats_t stats {};
  stats.dynamic_range = 1;
  stats.display_hdr = false;
  stats.hdr_metadata_available = false;
  stats.stream_hdr_enabled = false;
  stats.color_coding = "SDR (Rec. 709)";

  const auto policy = nvhttp::build_stream_policy_json_for_tests(
    client,
    stats,
    nlohmann::json::object()
  );

  EXPECT_TRUE(policy.value("hdr_requested", false));
  EXPECT_FALSE(policy.value("hdr_active", true));
  EXPECT_EQ(policy.value("hdr_effective_mode", std::string {}), "sdr_10bit");
  EXPECT_EQ(policy.value("hdr_downgrade_reason", std::string {}), "display_not_hdr");
  EXPECT_NE(policy.dump().find("10-bit SDR, not HDR"), std::string::npos);
  EXPECT_NE(policy.dump().find("hdr_downgraded"), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, SessionHealthFlagsHdrSourceMissingAsActionableIssue) {
  stream_stats::stats_t stats {};
  stats.dynamic_range = 1;
  stats.display_hdr = false;
  stats.hdr_metadata_available = false;
  stats.stream_hdr_enabled = false;
  stats.color_coding = "SDR (Rec. 709)";

  const auto health = nvhttp::build_session_health_json_for_tests(
    stats,
    false,
    "Nova Client",
    "Steam Big Picture"
  );

  EXPECT_EQ(health.value("primary_issue", std::string {}), "hdr_downgraded");
  EXPECT_EQ(health.value("grade", std::string {}), "watch");
  EXPECT_EQ(health.value("limiting_factor", std::string {}), "hdr");
  EXPECT_EQ(health.value("hdr_effective_mode", std::string {}), "sdr_10bit");
  EXPECT_EQ(health.value("hdr_downgrade_reason", std::string {}), "display_not_hdr");
  EXPECT_NE(health.dump().find("10-bit SDR, not HDR"), std::string::npos);
  EXPECT_NE(health.dump().find("hdr_downgraded"), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, SessionHealthFlagsHeadlessHdrUnavailableSeparately) {
  stream_stats::stats_t stats {};
  stats.dynamic_range = 1;
  stats.runtime_effective_headless = true;
  stats.display_hdr = false;
  stats.hdr_metadata_available = false;
  stats.stream_hdr_enabled = false;
  stats.color_coding = "SDR (Rec. 709)";

  const auto health = nvhttp::build_session_health_json_for_tests(
    stats,
    false,
    "Nova Client",
    "Steam Big Picture"
  );

  EXPECT_EQ(health.value("primary_issue", std::string {}), "hdr_downgraded");
  EXPECT_EQ(health.value("hdr_effective_mode", std::string {}), "sdr_10bit");
  EXPECT_EQ(health.value("hdr_downgrade_reason", std::string {}), "headless_hdr_unavailable");
  EXPECT_NE(health.dump().find("Private Stream"), std::string::npos);
  EXPECT_NE(health.dump().find("physical or virtual HDR-capable display path"), std::string::npos);
}

#ifdef __linux__
TEST(ProcessRuntimeConfigTests, MissionControlPolicyIncludesLinuxGpuProfileForVaapiCaptureTruth) {
  linux_cage_compositor_guard_t linux_guard;
  TempFileGuard render_node("vaapi-capture-truth");
  config::video.adapter_name = render_node.string();
  config::video.linux_display.use_cage_compositor = true;
  config::video.linux_display.prefer_gpu_native_capture = true;

  crypto::named_cert_t client {};
  client.name = "Steam Deck OLED";
  client.uuid = "amd-vaapi-client";

  stream_stats::stats_t stats {};
  stats.runtime_effective_headless = true;
  stats.capture_transport = platf::frame_transport_e::shm;
  stats.capture_residency = platf::frame_residency_e::cpu;
  stats.capture_format = platf::frame_format_e::bgra8;
  stats.capture_device = render_node.string();
  stats.encode_target_device = "vaapi";
  stats.encode_target_residency = platf::frame_residency_e::gpu;
  stats.encode_target_format = platf::frame_format_e::nv12;

  const auto policy = nvhttp::build_stream_policy_json_for_tests(
    client,
    stats,
    nlohmann::json::object()
  );

  ASSERT_TRUE(policy.contains("linux_gpu_profile"));
  const auto &profile = policy.at("linux_gpu_profile");
  EXPECT_EQ(profile.at("encoder_api"), "vaapi");
  EXPECT_EQ(profile.at("encoder_adapter"), render_node.string());
  EXPECT_EQ(profile.at("capture_device"), render_node.string());
  EXPECT_TRUE(profile.at("adapter_matches_capture_device"));
  EXPECT_TRUE(profile.at("gpu_native_requested"));
  EXPECT_FALSE(profile.at("gpu_native_succeeded"));
}
#endif

TEST(ProcessRuntimeConfigTests, InitialTerminateDoesNotResetAdaptiveBitrateMax) {
#ifdef __linux__
  linux_cage_compositor_guard_t linux_guard;
  config::video.linux_display.auto_manage_displays = false;
  config::video.linux_display.use_cage_compositor = false;
#endif
  const auto original_max = config::video.adaptive_bitrate.max_bitrate_kbps;
  config::video.adaptive_bitrate.max_bitrate_kbps = 100000;

  proc::proc_t process {boost::process::v1::environment {}, {}};
  process.terminate(false, false);

  EXPECT_EQ(100000, config::video.adaptive_bitrate.max_bitrate_kbps);
  config::video.adaptive_bitrate.max_bitrate_kbps = original_max;
}

#ifdef __linux__
TEST(ProcessRuntimeConfigTests, MangoHudToolKeepsManualOverridesAndExcludesDesktopAndSteamBigPicture) {
  proc::ctx_t game {};
  game.uuid = "a7307780-a012-44f8-a29c-1a44d8aa0821";
  game.name = "miXeD demo";
  game.cmd = "/usr/bin/true";
  EXPECT_TRUE(proc::can_use_mangohud_tool(game));
  game.env_vars["MANGOHUD"] = "0";
  EXPECT_FALSE(proc::can_use_mangohud_tool(game));
  game.env_vars.clear();
  game.cmd = "steam steam://open/bigpicture";
  EXPECT_FALSE(proc::can_use_mangohud_tool(game));
  game.cmd.clear();
  EXPECT_FALSE(proc::can_use_mangohud_tool(game));
}

TEST(ProcessRuntimeConfigTests, DirectHeadlessCageSuppressesInheritedMangoHud) {
  proc::ctx_t app {};
  app.name = "Portal";
  app.source = "steam";
  app.steam_appid = "400";
  app.detached = {"setsid steam steam://rungameid/400"};

  EXPECT_FALSE(proc::cage_mangohud_allowed_for_session_for_tests(app, true, true));

  app.env_vars["MANGOHUD"] = "1";
  EXPECT_TRUE(proc::cage_mangohud_allowed_for_session_for_tests(app, true, true));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureNeverAllowsCageMangoHud) {
  proc::ctx_t app {};
  app.name = "Steam Big Picture";
  app.detached = {"setsid steam -gamepadui"};
  app.env_vars["MANGOHUD"] = "1";

  EXPECT_FALSE(proc::cage_mangohud_allowed_for_session_for_tests(app, true, true));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureLauncherIsTheEntryThatOpensBigPictureNotAGame) {
  proc::ctx_t bundled {};
  bundled.name = "Steam Big Picture";
  bundled.detached = {"setsid steam -gamepadui"};
  EXPECT_TRUE(proc::is_steam_big_picture_launcher(bundled));

  proc::ctx_t uri {};
  uri.name = "Couch";
  uri.cmd = "steam steam://open/bigpicture";
  EXPECT_TRUE(proc::is_steam_big_picture_launcher(uri));

  // A renamed entry is still recognised by the command it runs.
  proc::ctx_t renamed {};
  renamed.name = "Living Room Steam";
  renamed.detached = {"setsid steam -gamepadui"};
  EXPECT_TRUE(proc::is_steam_big_picture_launcher(renamed));

  // A Steam game is one game, even when it opens through Big Picture.
  proc::ctx_t game {};
  game.name = "Control Ultimate Edition";
  game.source = "steam";
  game.steam_appid = "870780";
  game.detached = {"setsid steam -gamepadui", "setsid steam steam://rungameid/870780"};
  EXPECT_FALSE(proc::is_steam_big_picture_launcher(game));

  proc::ctx_t desktop {};
  desktop.name = "Desktop";
  EXPECT_FALSE(proc::is_steam_big_picture_launcher(desktop));
}

TEST(ProcessRuntimeConfigTests, TheLowResDesktopSampleIsRecognisedOnlyWhileUnchanged) {
  proc::ctx_t sample {};
  sample.name = "Low Res Desktop";
  sample.image_path = "desktop.png";
  sample.desktop_mirror = true;
  sample.prep_cmds = {{"xrandr --output HDMI-1 --mode 1920x1080", "xrandr --output HDMI-1 --mode 1920x1200", false}};
  EXPECT_TRUE(proc::is_stock_low_res_desktop(sample));

  // An upgraded host's copy has no desktop-mirror flag and is still the same sample.
  auto upgraded = sample;
  upgraded.desktop_mirror = false;
  EXPECT_TRUE(proc::is_stock_low_res_desktop(upgraded));

  auto renamed = sample;
  renamed.name = "Couch Desktop";
  EXPECT_FALSE(proc::is_stock_low_res_desktop(renamed)) << "a renamed entry is the player's";

  auto own_output = sample;
  own_output.prep_cmds = {{"xrandr --output DP-2 --mode 1920x1080", "xrandr --output DP-2 --mode 2560x1440", false}};
  EXPECT_FALSE(proc::is_stock_low_res_desktop(own_output)) << "a prep command of their own makes it theirs";

  auto more_steps = sample;
  more_steps.prep_cmds.push_back({"notify-send streaming", "", false});
  EXPECT_FALSE(proc::is_stock_low_res_desktop(more_steps));

  auto launches = sample;
  launches.cmd = "/usr/bin/a-game";
  EXPECT_FALSE(proc::is_stock_low_res_desktop(launches));
}

TEST(ProcessRuntimeConfigTests, TheLowResDesktopSampleIsRecognisedBehindGlobalPrepCommands) {
  // Parsing puts the host's global prep commands ahead of the app's own, so a host with any of
  // them kept the sample in its library when the check read the first entry.
  const auto file_path = test_paths::root() / "low_res_desktop_global_prep.json";
  const nlohmann::json apps_file = {
    {"version", 14},
    {"apps", {
      {
        {"name", "Low Res Desktop"},
        {"uuid", "66666666-6666-4666-8666-666666666666"},
        {"image-path", "desktop.png"},
        {"prep-cmd", {{{"do", "xrandr --output HDMI-1 --mode 1920x1080"}, {"undo", "xrandr --output HDMI-1 --mode 1920x1200"}}}}
      },
      {
        {"name", "Low Res Desktop"},
        {"uuid", "77777777-7777-4777-8777-777777777777"},
        {"image-path", "desktop.png"},
        {"exclude-global-prep-cmd", true},
        {"prep-cmd", {{{"do", "xrandr --output HDMI-1 --mode 1920x1080"}, {"undo", "xrandr --output HDMI-1 --mode 1920x1200"}}}}
      }
    }}
  };

  const auto saved = config::sunshine.prep_cmds;
  config::sunshine.prep_cmds.clear();
  config::sunshine.prep_cmds.emplace_back(std::string {"notify-send streaming"}, std::string {""}, false);
  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps_file.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  config::sunshine.prep_cmds = saved;
  std::filesystem::remove(file_path);
  ASSERT_TRUE(parsed_proc.has_value());

  std::size_t recognised = 0;
  for (const auto &app : parsed_proc->get_apps()) {
    if (app.uuid == "66666666-6666-4666-8666-666666666666") {
      EXPECT_EQ(app.prep_cmds.size(), 2u) << "the global command runs ahead of the sample's own";
      EXPECT_TRUE(proc::is_stock_low_res_desktop(app));
      ++recognised;
    } else if (app.uuid == "77777777-7777-4777-8777-777777777777") {
      EXPECT_EQ(app.prep_cmds.size(), 1u);
      EXPECT_TRUE(proc::is_stock_low_res_desktop(app)) << "a sample that opts out of the global list is still the sample";
      ++recognised;
    }
  }
  EXPECT_EQ(recognised, 2u);
}

TEST(ProcessRuntimeConfigTests, TheLibraryDesktopTileIsDesktopNotTheLowResSample) {
  // Nova's desktop tile opened Low Res Desktop on every host that had both: the library left out
  // the entry named Desktop, and the sample's HDMI-1 xrandr prep command failed on each launch.
  const auto nvhttp = read_source_file_for_contract("src/nvhttp.cpp");
  const auto games = nvhttp.substr(nvhttp.find("auto polarisGames = [](resp_https_t response, req_https_t request) {"));
  const auto listing = games.substr(0, games.find("\n    auto polaris"));
  EXPECT_EQ(listing.find("if (app.name == \"Desktop\") continue;"), std::string::npos) << "Desktop is the desktop tile";
  EXPECT_NE(listing.find("if (has_desktop && proc::is_stock_low_res_desktop(app)) continue;"), std::string::npos)
    << "the sample is left out only beside a Desktop entry, so a host without one keeps a desktop tile";

  const auto defaults = nlohmann::json::parse(read_source_file_for_contract("src_assets/linux/assets/apps.json"));
  std::vector<std::string> names;
  for (const auto &app : defaults.at("apps")) {
    names.push_back(app.at("name").get<std::string>());
  }
  EXPECT_NE(std::find(names.begin(), names.end(), "Desktop"), names.end());
  EXPECT_EQ(std::find(names.begin(), names.end(), "Low Res Desktop"), names.end()) << "new installs no longer get the sample";
}

TEST(ProcessRuntimeConfigTests, AnEntryThatLaunchesNothingStreamsTheDesktop) {
  // Low Res Desktop as an upgraded host's apps.json still has it: no desktop-mirror flag, a
  // resolution prep command, nothing to launch.
  proc::ctx_t upgraded_low_res {};
  upgraded_low_res.name = "Low Res Desktop";
  upgraded_low_res.image_path = "desktop.png";
  upgraded_low_res.prep_cmds = {{"xrandr --output HDMI-1 --mode 1920x1080", "xrandr --output HDMI-1 --mode 1920x1200", false}};
  EXPECT_FALSE(upgraded_low_res.desktop_mirror);
  EXPECT_TRUE(proc::launches_nothing(upgraded_low_res));

  proc::ctx_t manual_blank {};
  manual_blank.name = "Couch Desktop";
  manual_blank.source = "manual";
  manual_blank.cmd = "  ";
  manual_blank.detached = {""};
  EXPECT_TRUE(proc::launches_nothing(manual_blank));

  proc::ctx_t with_cmd {};
  with_cmd.name = "A Game";
  with_cmd.cmd = "/usr/bin/a-game";
  EXPECT_FALSE(proc::launches_nothing(with_cmd));

  proc::ctx_t with_detached {};
  with_detached.name = "Lutris";
  with_detached.detached = {"setsid lutris"};
  EXPECT_FALSE(proc::launches_nothing(with_detached));

  // An older Steam library entry launches through its app id alone.
  proc::ctx_t steam_by_appid {};
  steam_by_appid.name = "Disco Elysium";
  steam_by_appid.steam_appid = "632470";
  EXPECT_FALSE(proc::launches_nothing(steam_by_appid));

  proc::ctx_t rom {};
  rom.name = "Game One";
  rom.emulator = "eden";
  rom.rom_path = "/games/switch/one.nsp";
  EXPECT_FALSE(proc::launches_nothing(rom));

  for (const auto *source : {"steam", "lutris", "heroic"}) {
    proc::ctx_t imported {};
    imported.name = "Imported";
    imported.source = source;
    EXPECT_FALSE(proc::launches_nothing(imported)) << source;
  }
}

TEST(ProcessRuntimeConfigTests, PlayHistoryDistinguishesGamesOnDesktopDisplayFromDesktopAndLaunchers) {
  proc::ctx_t app {};
  app.uuid = "game";
  app.name = "Shared Name";
  app.source = "manual";
  app.desktop_mirror = true;
  EXPECT_FALSE(proc::records_play_history(app));
  app.cmd = "play-the-game";
  EXPECT_TRUE(proc::records_play_history(app));
  EXPECT_FALSE(proc::is_one_game(app));  // Existing artwork matching policy.
  app.uuid = FALLBACK_DESKTOP_UUID;
  EXPECT_FALSE(proc::records_play_history(app));
  app.uuid = "launcher";
  app.source = "heroic";
  app.cmd = "heroic";
  EXPECT_FALSE(proc::records_play_history(app));
}

TEST(ProcessRuntimeConfigTests, OnlyAnEntryThatNamesItsGameIsOneGame) {
  // The entries a pc-papi library actually had when a title lookup gave Heroic the completion
  // time of a game called Heroic Dungeon.
  proc::ctx_t heroic {};
  heroic.name = "Heroic";
  heroic.source = "heroic";
  heroic.detached = {"setsid flatpak run com.heroicgameslauncher.hgl"};
  EXPECT_FALSE(proc::is_one_game(heroic));

  proc::ctx_t heroic_game {};
  heroic_game.name = "Alan Wake 2";
  heroic_game.source = "heroic";
  heroic_game.heroic_app_name = "dc9d2e595d0e4650b35d659f90d41059";
  heroic_game.detached = {"setsid flatpak run com.heroicgameslauncher.hgl 'heroic://launch?appName=dc9d2e595d0e4650b35d659f90d41059'"};
  EXPECT_TRUE(proc::is_one_game(heroic_game));

  proc::ctx_t lutris {};
  lutris.name = "Lutris";
  lutris.source = "lutris";
  lutris.detached = {"setsid lutris"};
  EXPECT_FALSE(proc::is_one_game(lutris));

  proc::ctx_t lutris_game {};
  lutris_game.name = "PEAK";
  lutris_game.source = "lutris";
  lutris_game.lutris_slug = "peak";
  lutris_game.detached = {"setsid lutris lutris:rungame/peak"};
  EXPECT_TRUE(proc::is_one_game(lutris_game));

  proc::ctx_t emulator {};
  emulator.name = "Eden";
  emulator.source = "emulator";
  emulator.emulator = "eden";
  emulator.cmd = "flatpak run dev.eden_emu.eden";
  EXPECT_FALSE(proc::is_one_game(emulator));

  proc::ctx_t rom {};
  rom.name = "The Legend of Zelda - Breath of the Wild";
  rom.source = "emulator";
  rom.emulator = "eden";
  rom.rom_path = "/games/switch/botw.xci";
  EXPECT_TRUE(proc::is_one_game(rom));

  proc::ctx_t big_picture {};
  big_picture.name = "Steam Big Picture";
  big_picture.detached = {"setsid steam -gamepadui"};
  EXPECT_FALSE(proc::is_one_game(big_picture));

  proc::ctx_t desktop {};
  desktop.name = "Desktop";
  desktop.desktop_mirror = true;
  EXPECT_FALSE(proc::is_one_game(desktop));

  // An upgraded host's Low Res Desktop has no flag and launches nothing.
  proc::ctx_t low_res {};
  low_res.name = "Low Res Desktop";
  EXPECT_FALSE(proc::is_one_game(low_res));

  proc::ctx_t steam_game {};
  steam_game.name = "Hades";
  steam_game.source = "steam";
  steam_game.steam_appid = "1145360";
  steam_game.detached = {"setsid steam steam://rungameid/1145360"};
  EXPECT_TRUE(proc::is_one_game(steam_game));

  // Whatever a player added by hand is taken at its word.
  proc::ctx_t manual {};
  manual.name = "A Game";
  manual.source = "manual";
  manual.cmd = "/usr/bin/a-game";
  EXPECT_TRUE(proc::is_one_game(manual));
}

TEST(ProcessMigrationTests, ReadsTheGameIdentityHeroicAndLutrisImportsCarry) {
  const auto file_path = test_paths::root() / "launcher_game_identity.json";
  const nlohmann::json apps_file = {
    {"version", 14},
    {"apps", {
      {
        {"name", "Heroic"},
        {"uuid", "33333333-3333-4333-8333-333333333333"},
        {"source", "heroic"},
        {"detached", {"setsid flatpak run com.heroicgameslauncher.hgl"}}
      },
      {
        {"name", "Alan Wake 2"},
        {"uuid", "44444444-4444-4444-8444-444444444444"},
        {"source", "heroic"},
        {"heroic-app-name", "dc9d2e595d0e4650b35d659f90d41059"},
        {"heroic-store", "epic"}, {"heroic-runner", "legendary"}, {"heroic-install", "flatpak"},
        {"detached", {"setsid flatpak run com.heroicgameslauncher.hgl 'heroic://launch?appName=dc9d2e595d0e4650b35d659f90d41059'"}}
      },
      {
        {"name", "PEAK"},
        {"uuid", "55555555-5555-4555-8555-555555555555"},
        {"source", "lutris"},
        {"lutris-slug", "peak"},
        {"detached", {"setsid lutris lutris:rungame/peak"}}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps_file.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &apps = parsed_proc->get_apps();
  const auto by_uuid = [&](const std::string &uuid) {
    return std::find_if(apps.begin(), apps.end(), [&](const auto &app) {
      return app.uuid == uuid;
    });
  };
  const auto heroic = by_uuid("33333333-3333-4333-8333-333333333333");
  const auto heroic_game = by_uuid("44444444-4444-4444-8444-444444444444");
  const auto lutris_game = by_uuid("55555555-5555-4555-8555-555555555555");
  ASSERT_NE(heroic, apps.end());
  ASSERT_NE(heroic_game, apps.end());
  ASSERT_NE(lutris_game, apps.end());
  EXPECT_EQ(heroic->heroic_app_name, "");
  EXPECT_FALSE(proc::is_one_game(*heroic));
  EXPECT_EQ(heroic_game->heroic_app_name, "dc9d2e595d0e4650b35d659f90d41059");
  EXPECT_EQ(heroic_game->heroic_store, "epic");
  EXPECT_EQ(heroic_game->heroic_runner, "legendary");
  EXPECT_EQ(heroic_game->heroic_install, "flatpak");
  EXPECT_TRUE(proc::is_one_game(*heroic_game));
  EXPECT_EQ(lutris_game->lutris_slug, "peak");
  EXPECT_TRUE(proc::is_one_game(*lutris_game));

  std::filesystem::remove(file_path);
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardIsScopedToPrivateCompatibilitySessions) {
  proc::ctx_t big_picture {};
  big_picture.name = "Steam Big Picture";
  big_picture.detached = {"setsid steam -gamepadui"};

  EXPECT_TRUE(proc::steam_big_picture_input_guard_enabled_for_tests(big_picture, true, false, false));
  EXPECT_FALSE(proc::steam_big_picture_input_guard_enabled_for_tests(big_picture, false, false, false));
  EXPECT_FALSE(proc::steam_big_picture_input_guard_enabled_for_tests(big_picture, true, true, false));
  EXPECT_FALSE(proc::steam_big_picture_input_guard_enabled_for_tests(big_picture, true, false, true));

  proc::ctx_t compatibility_game {};
  compatibility_game.name = "MOUSE";
  compatibility_game.source = "steam";
  compatibility_game.steam_appid = "2416450";
  compatibility_game.steam_launch_mode = "big-picture";
  compatibility_game.detached = {
    "setsid steam -gamepadui",
    "setsid steam steam://rungameid/2416450",
  };
  EXPECT_TRUE(proc::steam_big_picture_input_guard_enabled_for_tests(compatibility_game, true, false, false));
  EXPECT_FALSE(proc::steam_big_picture_input_guard_enabled_for_tests(compatibility_game, true, false, true));

  compatibility_game.steam_launch_mode = "direct";
  compatibility_game.detached = {"setsid steam steam://rungameid/2416450"};
  EXPECT_FALSE(proc::steam_big_picture_input_guard_enabled_for_tests(compatibility_game, true, false, false));
}

TEST(ProcessRuntimeConfigTests, GamescopeNestedSessionTargetsSteamGamesAndBigPictureWithoutAnHdrGate) {
  proc::ctx_t steam_game {};
  steam_game.name = "Palworld";
  steam_game.source = "steam";
  steam_game.steam_appid = "1623730";
  steam_game.detached = {"setsid steam steam://rungameid/1623730"};

  const auto game_target = proc::resolve_nested_gamescope_session_target_for_tests(
    true,
    steam_game
  );
  ASSERT_TRUE(game_target.has_value());
  EXPECT_EQ(*game_target, "1623730");

  proc::ctx_t big_picture {};
  big_picture.name = "Steam Big Picture";
  big_picture.detached = {"setsid steam -gamepadui"};

  const auto big_picture_target = proc::resolve_nested_gamescope_session_target_for_tests(
    true,
    big_picture
  );
  ASSERT_TRUE(big_picture_target.has_value());
  EXPECT_TRUE(big_picture_target->empty())
    << "an empty appid selects the helper's supported Big Picture start mode";

  proc::ctx_t non_steam {};
  non_steam.name = "Desktop";
  EXPECT_FALSE(proc::resolve_nested_gamescope_session_target_for_tests(true, non_steam).has_value());
  EXPECT_FALSE(proc::resolve_nested_gamescope_session_target_for_tests(false, steam_game).has_value());
}

TEST(ProcessRuntimeConfigTests, PrivateRuntimeSteamIntegrationOnlyForLaunchesThatUseSteam) {
  // Issue #800: gamescope --steam shows only windows with a Steam app ID, so a
  // non-Steam app in Gamescope Stream must get an owned runtime without it.
  proc::ctx_t steam_game {};
  steam_game.name = "Control";
  steam_game.source = "steam";
  steam_game.steam_appid = "870780";
  steam_game.detached = {"setsid steam steam://rungameid/870780"};
  EXPECT_TRUE(proc::private_runtime_steam_integration_for_tests(steam_game));

  proc::ctx_t steam_uri {};
  steam_uri.name = "Steam shortcut";
  steam_uri.cmd = "steam steam://rungameid/870780";
  EXPECT_TRUE(proc::private_runtime_steam_integration_for_tests(steam_uri));

  proc::ctx_t applaunch {};
  applaunch.name = "Applaunch";
  applaunch.detached = {"steam -applaunch 870780"};
  EXPECT_TRUE(proc::private_runtime_steam_integration_for_tests(applaunch));

  proc::ctx_t big_picture {};
  big_picture.name = "Steam Big Picture";
  big_picture.detached = {"setsid steam -gamepadui"};
  EXPECT_TRUE(proc::private_runtime_steam_integration_for_tests(big_picture));

  proc::ctx_t chart {};
  chart.name = "HDR test chart";
  chart.cmd = "ffplay -fs -vulkan_params enable=1 -i /opt/charts/hdr10.mkv";
  EXPECT_FALSE(proc::private_runtime_steam_integration_for_tests(chart));

  proc::ctx_t vkcube {};
  vkcube.name = "vkcube";
  vkcube.detached = {"vkcube --wsi xcb"};
  EXPECT_FALSE(proc::private_runtime_steam_integration_for_tests(vkcube));

  proc::ctx_t desktop {};
  desktop.name = "Desktop";
  EXPECT_FALSE(proc::private_runtime_steam_integration_for_tests(desktop));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardUsesAppHomeForLogPath) {
  proc::ctx_t app {};
  app.env_vars["HOME"] = "/tmp/polaris-app-home";
  boost::process::v1::environment host_env;
  host_env["HOME"] = "/tmp/polaris-host-home";

  EXPECT_EQ(
    proc::steam_big_picture_log_path_for_tests(app, host_env),
    "/tmp/polaris-app-home/.local/share/Steam/logs/gameprocess_log.txt"
  );
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardSnapshotsIdentityAndEofFromOneDescriptor) {
  EXPECT_TRUE(proc::steam_big_picture_atomic_snapshot_survives_path_replacement_for_tests());
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardBindsWatcherStreamToPinnedDescriptor) {
  EXPECT_TRUE(proc::steam_big_picture_pinned_stream_survives_path_replacement_for_tests());
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardParsesOnlyPositiveGameLifecycleRecords) {
  const auto started = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:23:37] AppID 2416450 adding PID 938289 as a tracked process \"SteamLaunch AppId=2416450 -- steam-launch-wrapper --\""
  );
  EXPECT_EQ(started.kind, proc::steam_game_process_event_kind_e::started);
  EXPECT_EQ(started.appid, "2416450");

  const auto stopped = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:27:10] Remove 2416450 from running list"
  );
  EXPECT_EQ(stopped.kind, proc::steam_game_process_event_kind_e::stopped);
  EXPECT_EQ(stopped.appid, "2416450");

  const auto helper = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:23:38] AppID 250820 adding PID 938300 as a tracked process"
  );
  EXPECT_EQ(helper.kind, proc::steam_game_process_event_kind_e::none);

  const auto missing_wrapper = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:23:37] AppID 2416450 adding PID 938289 as a tracked process \"SteamLaunch AppId=2416450 -- MOUSE.exe\""
  );
  EXPECT_EQ(missing_wrapper.kind, proc::steam_game_process_event_kind_e::none);

  const auto mismatched = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:23:37] AppID 2416450 adding PID 938289 as a tracked process \"SteamLaunch AppId=999 -- steam-launch-wrapper --\""
  );
  EXPECT_EQ(mismatched.kind, proc::steam_game_process_event_kind_e::none);

  const auto embedded_remove = proc::parse_steam_game_process_event_for_tests(
    "[2026-07-14 16:23:37] AppID 999 adding PID 123 as a tracked process \"--title Remove 2416450 from running list\""
  );
  EXPECT_EQ(embedded_remove.kind, proc::steam_game_process_event_kind_e::none);
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardClosesOnceAndReopensAfterLastGame) {
  std::unordered_set<std::string> active_appids;
  const std::string start_mouse =
    "AppID 2416450 adding PID 938289 as a tracked process \"SteamLaunch AppId=2416450 -- steam-launch-wrapper --\"";
  const std::string start_second =
    "AppID 883710 adding PID 938400 as a tracked process \"SteamLaunch AppId=883710 -- steam-launch-wrapper --\"";

  auto transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, start_mouse);
  EXPECT_TRUE(transition.close_big_picture);
  EXPECT_FALSE(transition.open_big_picture);
  EXPECT_EQ(transition.active_games, 1u);

  transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, start_mouse);
  EXPECT_FALSE(transition.close_big_picture);
  EXPECT_FALSE(transition.open_big_picture);
  EXPECT_EQ(transition.active_games, 1u);

  transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, start_second);
  EXPECT_FALSE(transition.close_big_picture);
  EXPECT_FALSE(transition.open_big_picture);
  EXPECT_EQ(transition.active_games, 2u);

  transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, "Remove 2416450 from running list");
  EXPECT_FALSE(transition.close_big_picture);
  EXPECT_FALSE(transition.open_big_picture);
  EXPECT_EQ(transition.active_games, 1u);

  transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, "Remove 883710 from running list");
  EXPECT_FALSE(transition.close_big_picture);
  EXPECT_TRUE(transition.open_big_picture);
  EXPECT_EQ(transition.active_games, 0u);

  transition = proc::apply_steam_big_picture_guard_event_for_tests(active_appids, "Remove 999 from running list");
  EXPECT_FALSE(transition.close_big_picture);
  EXPECT_FALSE(transition.open_big_picture);
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardTailsOnlyNewLifecycleRecords) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::appended_lifecycle
  );
  EXPECT_EQ(actions, (std::vector<std::string> {"close/bigpicture", "open/bigpicture"}));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardRetriesFailedCloseDispatch) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::close_dispatch_retry
  );
  EXPECT_EQ(
    actions,
    (std::vector<std::string> {"close/bigpicture", "close/bigpicture"})
  );
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardRetriesFailedOpenDispatch) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::open_dispatch_retry
  );
  EXPECT_EQ(
    actions,
    (std::vector<std::string> {"close/bigpicture", "open/bigpicture", "open/bigpicture"})
  );
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardDoesNotReopenBeforeIsolatedSteamCleanup) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::teardown_while_closed
  );
  EXPECT_EQ(actions, (std::vector<std::string> {"close/bigpicture"}));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardRestoresAfterLogTruncation) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::truncation_while_closed
  );
  EXPECT_EQ(actions, (std::vector<std::string> {"close/bigpicture", "open/bigpicture"}));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardDisablesAfterLogReplacementWithoutReplayingStaleRecords) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::replacement_with_stale_records_while_closed
  );
  EXPECT_EQ(actions, (std::vector<std::string> {"close/bigpicture", "open/bigpicture"}));
}

TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardDisablesIfLogChangesBeforeWatcherStarts) {
  const auto actions = proc::run_steam_big_picture_guard_file_scenario_for_tests(
    proc::steam_big_picture_guard_file_scenario_e::replacement_before_watcher_start
  );
  EXPECT_TRUE(actions.empty());
}

TEST(ProcessRuntimeConfigTests, PreCageSteamTerminationRequiresImmutableCageAndExactSessionOwnership) {
  proc::ctx_t steam_app {};
  steam_app.source = "steam";
  steam_app.steam_appid = "2416450";
  steam_app.detached = {"setsid steam steam://rungameid/2416450"};

  EXPECT_TRUE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, true, true, false, true
  ));
  // Unowned desktop Steam must not block terminating session-owned Steam.
  EXPECT_TRUE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, true, true, true, true
  ));
  EXPECT_FALSE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, true, true, false, false
  ));
  EXPECT_FALSE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, false, true, true, false, true
  ));
  EXPECT_FALSE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, false, true, false, true
  ));
  EXPECT_FALSE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, true, false, false, true
  ));

  proc::ctx_t non_steam_app {};
  non_steam_app.name = "Native Game";
  non_steam_app.cmd = "/usr/bin/native-game";
  EXPECT_FALSE(proc::should_terminate_session_owned_steam_before_cage_stop_for_tests(
    non_steam_app, true, true, true, false, true
  ));
}

TEST(ProcessRuntimeConfigTests, IsolatedSessionOwnershipRequiresExactNulDelimitedGeneration) {
  const std::string token = "private-generation-42";
  const std::string exact = std::string("HOME=/tmp") + char(0) +
                            "POLARIS_SESSION_INSTANCE_ID=" + token + char(0) +
                            "DISPLAY=:9" + char(0);
  EXPECT_TRUE(proc::isolated_session_environ_matches_for_tests(exact, token));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(exact, "other-generation"));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(
    "POLARIS_SESSION_INSTANCE_ID=" + token + "-suffix" + char(0), token
  ));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(
    "NOT_POLARIS_SESSION_INSTANCE_ID=" + token + char(0), token
  ));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(
    "PAYLOAD=POLARIS_SESSION_INSTANCE_ID=" + token + char(0), token
  ));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(
    "POLARIS_SESSION_INSTANCE_ID=" + token, token
  ));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests("", token));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(exact, ""));
  EXPECT_FALSE(proc::isolated_session_environ_matches_for_tests(
    std::string("POLARIS_SESSION_INSTANCE_ID=") + char(0), ""
  ));
  EXPECT_TRUE(proc::session_instance_environment_is_child_only_for_tests(token));
}

TEST(ProcessRuntimeConfigTests, ProcStartTimeParserHandlesParenthesizedNames) {
  std::ostringstream stat;
  stat << "123 (steam helper (private)) S";
  for (int field = 4; field <= 21; ++field) {
    stat << " 0";
  }
  stat << " 4242";
  EXPECT_EQ(proc::proc_start_time_from_stat_for_tests(stat.str()), std::optional<std::uint64_t> {4242});
  EXPECT_EQ(proc::proc_start_time_from_stat_for_tests("malformed"), std::nullopt);
}

TEST(ProcessRuntimeConfigTests, SteamPidfdCaptureRejectsStartTimeMismatch) {
  EXPECT_TRUE(proc::steam_pidfd_capture_identity_matches_for_tests(4242, 4242));
  EXPECT_FALSE(proc::steam_pidfd_capture_identity_matches_for_tests(4242, 4243));
  EXPECT_FALSE(proc::steam_pidfd_capture_identity_matches_for_tests(std::nullopt, 4242));
  EXPECT_FALSE(proc::steam_pidfd_capture_identity_matches_for_tests(4242, std::nullopt));
}

TEST(ProcessRuntimeConfigTests, ProcGroupSessionParserAcceptsInitNamespaceIdentifiers) {
  EXPECT_TRUE(proc::proc_group_session_from_stat_matches_for_tests("42 (wrapper) S 1 1 1", 1, 1));
  EXPECT_TRUE(proc::proc_group_session_from_stat_matches_for_tests("42 (helper (worker)) S 1 42 1", 42, 1));
  EXPECT_TRUE(proc::proc_group_session_from_stat_matches_for_tests("42 (private) S 1 42 42", 42, 42));
  EXPECT_FALSE(proc::proc_group_session_from_stat_matches_for_tests("42 (wrapper) S 1 1 1", 42, 42));
}

TEST(ProcessRuntimeConfigTests, ProcGroupSessionParserRejectsUnavailableOrInvalidMembership) {
  for (const auto stat : {"malformed", "42 (wrapper) S 1", "42 (wrapper) S 1 0 1",
                          "42 (wrapper) S 1 1 0", "42 (wrapper) S 1 -1 1", "42 (wrapper) S 1 1 -1"}) {
    SCOPED_TRACE(stat);
    EXPECT_FALSE(proc::proc_group_session_from_stat_matches_for_tests(stat, 1, 1));
  }
}

TEST(ProcessRuntimeConfigTests, GamescopeAttachedAuthorityFailsClosedAndRetriesTransientEmptyEnviron) {
  test_log_capture_t log;
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  linux_fd_guard_t ready_read {ready_pipe[0]};
  linux_fd_guard_t ready_write {ready_pipe[1]};
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    if (setsid() < 0) _exit(124);
    close(ready_read.fd);
    if (ready_write.fd != 3) {
      if (dup2(ready_write.fd, 3) < 0) _exit(126);
      close(ready_write.fd);
    }
    execl(
      "/usr/bin/env",
      "env",
      "GAMESCOPE_WAYLAND_DISPLAY=gamescope-0",
      "STEAM_COMPAT_APP_ID=4242",
      "POLARIS_SESSION_INSTANCE_ID=gamescope-attached-test",
      "/usr/bin/python3",
      "-c",
      // Signal readiness from the final executable, with the session credential already
      // in its exec environment. A shell announcing readiness before exec races /proc.
      "import os, signal\nos.write(3, b'x')\nos.close(3)\nwhile True: signal.pause()",
      static_cast<char *>(nullptr)
    );
    _exit(127);
  }
  linux_child_guard_t child_guard {child};
  close(ready_write.fd);
  ready_write.fd = -1;
  ASSERT_TRUE(wait_for_fd_event(ready_read.fd, POLLIN, std::chrono::seconds(2)))
    << "owned final executable did not become ready";
  char ready = 0;
  ASSERT_EQ(read(ready_read.fd, &ready, 1), 1);
  ASSERT_EQ(ready, 'x');
  const int child_fd = static_cast<int>(syscall(SYS_pidfd_open, child, 0));
  ASSERT_GE(child_fd, 0);
  linux_fd_guard_t child_pidfd {child_fd};

  EXPECT_FALSE(proc::terminate_gamescope_attached_clients_for_tests("4242", child));
  EXPECT_EQ(kill(child, 0), 0) << "PID-reuse simulation signalled the captured process";

  EXPECT_FALSE(proc::terminate_gamescope_attached_clients_for_tests("4242", -1, child));
  EXPECT_EQ(kill(child, 0), 0) << "unreadable live candidate allowed partial pidfd signaling";

  // A failed capture must fail the test and unwind the owned child guard, rather than
  // entering a blocking wait for a child that production deliberately kept alive.
  ASSERT_TRUE(proc::terminate_gamescope_attached_clients_for_tests("4242", -1, -1, child))
    << "one transient empty environ read did not recover within the bounded capture retry\n" << log.text();
  ASSERT_TRUE(wait_for_pidfd_exit(child_pidfd.fd, std::chrono::seconds(2)))
    << "successful cleanup did not stop the owned child\n" << log.text();
  int status = 0;
  ASSERT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
}

TEST(ProcessRuntimeConfigTests, GamescopeAttachedUnreadableLiveProcessFailsClosed) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    if (setsid() < 0) _exit(124);
    close(ready_pipe[0]);
    setenv("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0", 1);
    setenv("STEAM_COMPAT_APP_ID", "4242", 1);
    setenv("POLARIS_SESSION_INSTANCE_ID", "gamescope-attached-test", 1);
    if (prctl(PR_SET_NAME, "game-client", 0, 0, 0) != 0) _exit(125);
    if (prctl(PR_SET_DUMPABLE, 0) != 0) _exit(126);
    const char ready = 'x';
    (void) write(ready_pipe[1], &ready, 1);
    close(ready_pipe[1]);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};
  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);
  // Privileged runners may read even a nondumpable child's environment. Verify
  // this kernel-permission fixture's precondition, rather than assuming EACCES.
  const auto environ_path = "/proc/" + std::to_string(child) + "/environ";
  const int environ_fd = open(environ_path.c_str(), O_RDONLY | O_CLOEXEC);
  if (environ_fd >= 0) {
    close(environ_fd);
    GTEST_SKIP() << "Fixture reader can access a nondumpable child's environ";
  }
  ASSERT_TRUE(errno == EACCES || errno == EPERM)
    << "Fixture environment probe failed for a reason other than denied access";
  EXPECT_FALSE(proc::terminate_gamescope_attached_clients_for_tests("4242"));
  EXPECT_EQ(kill(child, 0), 0);
}

TEST(ProcessRuntimeConfigTests, GamescopeAttachedCleanupDrainsStrippedExactGenerationDescendant) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  setenv("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0", 1);
  setenv("STEAM_COMPAT_APP_ID", "4242", 1);
  setenv("POLARIS_SESSION_INSTANCE_ID", "gamescope-attached-test", 1);
  const pid_t root = fork();
  ASSERT_GE(root, 0);
  if (root == 0) {
    if (setsid() < 0) _exit(124);
    close(ready_pipe[0]);
    const std::string fd = std::to_string(ready_pipe[1]);
    const std::string command =
      "trap '' TERM; env -u GAMESCOPE_WAYLAND_DISPLAY -u STEAM_COMPAT_APP_ID "
      "-u POLARIS_SESSION_INSTANCE_ID /usr/bin/python3 -c \""
      "import os,signal; fd=" + fd + "; "
      "signal.signal(signal.SIGTERM, signal.SIG_IGN); "
      "os.write(fd, (str(os.getpid()) + '\\n').encode()); "
      "os.close(fd); signal.pause()\" & "
      "while :; do sleep 1; done";
    execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char *>(nullptr));
    _exit(127);
  }
  linux_child_guard_t root_guard {root};
  auto cleanup_group = [root]() {
    (void) kill(-root, SIGKILL);
    (void) kill(root, SIGKILL);
  };
  unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
  unsetenv("STEAM_COMPAT_APP_ID");
  unsetenv("POLARIS_SESSION_INSTANCE_ID");
  close(ready_pipe[1]);
  if (!wait_for_fd_event(ready_pipe[0], POLLIN, std::chrono::seconds(2))) {
    close(ready_pipe[0]);
    cleanup_group();
    FAIL() << "stripped descendant did not report exec-complete readiness";
  }
  char descendant_text[32] {};
  ssize_t count;
  do {
    count = read(ready_pipe[0], descendant_text, sizeof(descendant_text) - 1);
  } while (count < 0 && errno == EINTR);
  close(ready_pipe[0]);
  if (count <= 0) {
    cleanup_group();
    FAIL() << "stripped descendant readiness pipe closed without a pid";
  }
  const pid_t descendant = static_cast<pid_t>(std::strtol(descendant_text, nullptr, 10));
  if (descendant <= 1) {
    cleanup_group();
    FAIL() << "stripped descendant reported invalid pid: " << descendant_text;
  }
  const int descendant_fd = static_cast<int>(syscall(SYS_pidfd_open, descendant, 0));
  if (descendant_fd < 0) {
    const int pidfd_error = errno;
    cleanup_group();
    FAIL() << "pidfd_open failed for descendant " << descendant << ": " << std::strerror(pidfd_error);
  }
  linux_fd_guard_t descendant_pidfd {descendant_fd};
  const bool terminated = proc::terminate_gamescope_attached_clients_for_tests("4242");
  if (!terminated) {
    cleanup_group();
  }
  EXPECT_TRUE(terminated);
  if (terminated) {
    EXPECT_EQ(root_guard.wait(nullptr, 0), root);
  }
  const bool descendant_exited = wait_for_pidfd_exit(descendant_pidfd.fd, std::chrono::seconds(2));
  if (!descendant_exited) {
    cleanup_group();
  }
  EXPECT_TRUE(descendant_exited);
}

TEST(ProcessRuntimeConfigTests, GamescopeAttachedCleanupDrainsReparentedPrivateGroupDescendant) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  linux_fd_guard_t ready_read {ready_pipe[0]};
  linux_fd_guard_t ready_write {ready_pipe[1]};
  setenv("POLARIS_SESSION_INSTANCE_ID", "gamescope-attached-test", 1);
  const pid_t root = fork();
  ASSERT_GE(root, 0);
  if (root == 0) {
    close(ready_read.fd);
    if (setsid() < 0) _exit(124);
    if (ready_write.fd != 3) {
      if (dup2(ready_write.fd, 3) < 0) _exit(124);
      close(ready_write.fd);
    }
    // A failed fixture must not keep CTest's output pipes open through an
    // escaped child. Readiness still travels through its private descriptor.
    const int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd < 0 || dup2(null_fd, STDOUT_FILENO) < 0 || dup2(null_fd, STDERR_FILENO) < 0) _exit(125);
    if (null_fd > 3) close(null_fd);
    const char *program =
      "import os,signal,time\n"
      "middle=os.fork()\n"
      "if middle==0:\n"
      " descendant=os.fork()\n"
      " if descendant==0:\n"
      "  time.sleep(0.05)\n"
      "  os.setpgid(0,0)\n"
      "  os.write(3, str(os.getpid()).encode()+b'\\n')\n"
      "  os.close(3)\n"
      "  os.environ.clear()\n"
      "  signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
      "  while True: time.sleep(1)\n"
      " os._exit(0)\n"
      "os.waitpid(middle,0)\n"
      "signal.pause()\n";
    execl(
      "/usr/bin/env", "env",
      "POLARIS_SESSION_INSTANCE_ID=gamescope-attached-test",
      "/usr/bin/python3", "-c", program,
      static_cast<char *>(nullptr)
    );
    _exit(127);
  }
  linux_child_guard_t root_guard {root};
  close(ready_write.fd);
  ready_write.fd = -1;
  ASSERT_TRUE(wait_for_fd_event(ready_read.fd, POLLIN, std::chrono::seconds(2)));
  char descendant_text[32] {};
  ASSERT_GT(read(ready_read.fd, descendant_text, sizeof(descendant_text) - 1), 0);
  const pid_t descendant = static_cast<pid_t>(std::strtol(descendant_text, nullptr, 10));
  ASSERT_GT(descendant, 1);
  const int descendant_fd = static_cast<int>(syscall(SYS_pidfd_open, descendant, 0));
  if (descendant_fd < 0) {
    const int pidfd_error = errno;
    (void) kill(-root, SIGKILL);
    (void) kill(root, SIGKILL);
    FAIL() << "pidfd_open failed for descendant " << descendant << ": " << std::strerror(pidfd_error);
  }
  linux_pidfd_child_guard_t descendant_pidfd {descendant_fd};
  const bool terminated = proc::terminate_gamescope_attached_clients_for_tests("4242");
  if (!terminated) {
    (void) kill(-root, SIGKILL);
  }
  EXPECT_TRUE(terminated);
  EXPECT_EQ(root_guard.wait(nullptr, 0), root);
  EXPECT_TRUE(wait_for_pidfd_exit(descendant_pidfd.fd, std::chrono::seconds(2)));
}

TEST(ProcessRuntimeConfigTests, GamescopeAttachedCleanupRejectsUnownedSameAppProcess) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    close(ready_pipe[0]);
    setenv("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0", 1);
    setenv("STEAM_COMPAT_APP_ID", "4242", 1);
    setenv("POLARIS_SESSION_INSTANCE_ID", "other-generation", 1);
    const char ready = 'x';
    (void) write(ready_pipe[1], &ready, 1);
    close(ready_pipe[1]);
    execl("/bin/bash", "bash", "-c", "exec -a AppId=4242 /usr/bin/tail -f /dev/null", static_cast<char *>(nullptr));
    _exit(127);
  }
  linux_child_guard_t child_guard {child};
  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);

  bool observed = false;
  for (int attempt = 0; attempt < 100; ++attempt) {
    std::ifstream cmdline("/proc/" + std::to_string(child) + "/cmdline", std::ios::binary);
    const std::string bytes {
      std::istreambuf_iterator<char> {cmdline}, std::istreambuf_iterator<char> {}
    };
    if (bytes.find("AppId=4242") != std::string::npos) {
      observed = true;
      break;
    }
    usleep(10000);
  }
  ASSERT_TRUE(observed);
  // Nothing carries the current session credential: cleanup is already done
  // (game quit before cancel). That is success — do not fail closed and brick
  // later teardown. Foreign generations that only share AppId / attach env must
  // still be left alone.
  EXPECT_TRUE(proc::terminate_gamescope_attached_clients_for_tests("4242"));
  EXPECT_EQ(kill(child, 0), 0) << "other-generation gamescope client was signalled";
}

TEST(ProcessRuntimeConfigTests, SteamShutdownOwnershipRejectsUnmarkedActiveClients) {
  const std::string running_status = "Name:\tsteam\nState:\tS (sleeping)\n";
  const std::string zombie_status = "Name:\tsteam\nState:\tZ (zombie)\n";
  const std::string token = "private-generation-42";
  const std::string marker = "POLARIS_SESSION_INSTANCE_ID=" + token + char(0);

  EXPECT_TRUE(proc::steam_shutdown_process_is_unowned_active_for_tests(
    "steamwebhelper", "/opt/steam/steamwebhelper", "/opt/steam/steamwebhelper", running_status, "", token
  ));
  EXPECT_FALSE(proc::steam_shutdown_process_is_unowned_active_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", running_status, marker, token
  ));
  EXPECT_TRUE(proc::steam_shutdown_process_is_unowned_active_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", running_status,
    "POLARIS_SESSION_INSTANCE_ID=" + token + "-stale" + char(0), token
  ));
  EXPECT_FALSE(proc::steam_shutdown_process_is_unowned_active_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", zombie_status, "", token
  ));
}

TEST(ProcessRuntimeConfigTests, PidfdSteamTerminationSignalsOnlyCapturedChild) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_NE(child, -1);
  if (child == 0) {
    close(ready_pipe[0]);
    std::signal(SIGTERM, SIG_DFL);
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);
  const bool terminated = proc::terminate_pid_with_pidfd_for_tests(
    child, std::chrono::milliseconds(500), std::chrono::milliseconds(500)
  );
  if (!terminated) {
    child_guard.terminate_and_reap();
  }
  int status = 0;
  ASSERT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(terminated);
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGTERM);
}

TEST(ProcessRuntimeConfigTests, PidfdSteamTerminationBoundsGracefulWaitAndKillsSurvivor) {
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_NE(child, -1);
  if (child == 0) {
    close(ready_pipe[0]);
    std::signal(SIGTERM, SIG_IGN);
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);
  const auto started = std::chrono::steady_clock::now();
  const bool terminated = proc::terminate_pid_with_pidfd_for_tests(
    child, std::chrono::milliseconds(100), std::chrono::milliseconds(500)
  );
  const auto elapsed = std::chrono::steady_clock::now() - started;
  if (!terminated) {
    child_guard.terminate_and_reap();
  }
  int status = 0;
  ASSERT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(terminated);
  EXPECT_LT(elapsed, std::chrono::seconds(2));
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGKILL);
}

TEST(ProcessRuntimeConfigTests, PidfdSteamTerminationDeadlineSurvivesRepeatedEintr) {
#ifdef __linux__
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_NE(child, -1);
  if (child == 0) {
    close(ready_pipe[0]);
    std::signal(SIGTERM, SIG_IGN);
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);

  sigusr1_interruptions = 0;
  sigusr1_interrupt_guard_t signal_guard;
  ASSERT_TRUE(signal_guard.installed);
  const auto test_thread = pthread_self();
  std::atomic<bool> sender_ready {false};
  std::atomic<bool> call_active {false};
  std::atomic<bool> production_wait_entered {false};
  std::atomic<int> signals_sent_while_call_active {0};
  std::jthread interrupter([
    test_thread,
    &sender_ready,
    &call_active,
    &production_wait_entered,
    &signals_sent_while_call_active
  ](std::stop_token stop_token) {
    sender_ready.store(true, std::memory_order_release);
    while (!stop_token.stop_requested() && !production_wait_entered.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    const auto stop_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
    while (!stop_token.stop_requested() &&
           call_active.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < stop_at) {
      if (pthread_kill(test_thread, SIGUSR1) == 0 && call_active.load(std::memory_order_acquire)) {
        signals_sent_while_call_active.fetch_add(1, std::memory_order_relaxed);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  });
  while (!sender_ready.load(std::memory_order_acquire)) {
    std::this_thread::yield();
  }

  const auto handled_before_call = sigusr1_interruptions;
  call_active.store(true, std::memory_order_release);
  const auto started = std::chrono::steady_clock::now();
  const bool terminated = proc::terminate_pid_with_pidfd_after_wait_entry_for_tests(
    child,
    std::chrono::milliseconds(100),
    std::chrono::milliseconds(500),
    production_wait_entered
  );
  const auto elapsed = std::chrono::steady_clock::now() - started;
  const auto handled_at_return = sigusr1_interruptions;
  call_active.store(false, std::memory_order_release);
  interrupter.request_stop();
  interrupter.join();
  EXPECT_TRUE(production_wait_entered.load(std::memory_order_acquire));
  EXPECT_GT(signals_sent_while_call_active.load(std::memory_order_relaxed), 0);
  EXPECT_GT(handled_at_return, handled_before_call)
    << "SIGUSR1 must be handled after production enters pidfd wait and before it returns";
  EXPECT_TRUE(signal_guard.restore())
    << "signal disposition, mask, and pending state must restore explicitly";

  if (!terminated) {
    child_guard.terminate_and_reap();
  }
  int status = 0;
  ASSERT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(terminated);
  EXPECT_LT(elapsed, std::chrono::milliseconds(250));
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGKILL);
#else
  GTEST_SKIP() << "Linux-only pidfd interruption deadline";
#endif
}

TEST(ProcessRuntimeConfigTests, PidfdSteamTerminationDeadlineSurvivesZeroPollEintr) {
#ifdef __linux__
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_NE(child, -1);
  if (child == 0) {
    close(ready_pipe[0]);
    std::signal(SIGTERM, SIG_IGN);
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);

  const auto started = std::chrono::steady_clock::now();
  const bool terminated = proc::terminate_pid_with_forced_zero_poll_eintr_for_tests(
    child,
    std::chrono::milliseconds(50),
    std::chrono::milliseconds(50),
    80,
    std::chrono::milliseconds(5)
  );
  const auto elapsed = std::chrono::steady_clock::now() - started;

  int status = 0;
  const auto reaped = terminated ? child_guard.wait(&status, 0) : child_guard.terminate_and_reap(&status);
  ASSERT_EQ(reaped, child);
  EXPECT_FALSE(terminated);
  EXPECT_LT(elapsed, std::chrono::milliseconds(200));
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGKILL);
#else
  GTEST_SKIP() << "Linux-only pidfd zero-poll interruption deadline";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownUsesImmutableExactGeneration) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "production-wiring-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "Steam Big Picture";
  steam_app.cmd = "steam -gamepadui";

  auto spawn_steam_like = [&](bool marked, const char *argv0 = "steam") {
    const auto child = fork();
    EXPECT_GE(child, 0);
    if (child == 0) {
      if (marked) {
        setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      } else {
        unsetenv("POLARIS_SESSION_INSTANCE_ID");
      }
      execl("/bin/sleep", argv0, "60", nullptr);
      _exit(127);
    }
    return child;
  };
  auto wait_for_token = [&](pid_t pid) {
    const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
    for (int attempt = 0; attempt < 40; ++attempt) {
      std::ifstream environ("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      std::ostringstream bytes;
      bytes << environ.rdbuf();
      if (bytes.str().find(expected) != std::string::npos) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  };
  auto owned = spawn_steam_like(true);
  linux_child_guard_t owned_guard {owned};
  ASSERT_GT(owned, 0);
  ASSERT_TRUE(wait_for_token(owned));
  config::video.linux_display.use_cage_compositor = false;
  EXPECT_TRUE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  ));
  int status = 0;
  const auto owned_wait = owned_guard.wait(&status, WNOHANG);
  EXPECT_EQ(owned_wait, owned);
  if (owned_wait == 0) {
    EXPECT_EQ(owned_guard.terminate_and_reap(&status), owned);
  }

  auto faulted_owned = spawn_steam_like(true);
  linux_child_guard_t faulted_guard {faulted_owned};
  auto faulted_control = spawn_steam_like(true, "steamwebhelper");
  linux_child_guard_t faulted_control_guard {faulted_control};
  ASSERT_GT(faulted_owned, 0);
  ASSERT_GT(faulted_control, 0);
  ASSERT_TRUE(wait_for_token(faulted_owned));
  ASSERT_TRUE(wait_for_token(faulted_control));
  EXPECT_FALSE(proc::terminate_session_owned_steam_with_forced_capture_failure_for_tests(
    steam_app, true, token, faulted_owned
  ));
  EXPECT_EQ(faulted_guard.wait(&status, WNOHANG), 0)
    << "pre-cage ownership capture failure must preserve the faulted Steam process";
  EXPECT_EQ(faulted_control_guard.wait(&status, WNOHANG), 0)
    << "incomplete ownership capture must preserve other captured Steam processes";
  EXPECT_FALSE(proc::terminate_session_owned_steam_with_pidfd_open_error_for_tests(
    steam_app, true, token, faulted_owned
  ));
  EXPECT_EQ(faulted_guard.wait(&status, WNOHANG), 0)
    << "non-ESRCH pidfd_open failure must preserve the target Steam process";
  EXPECT_EQ(faulted_control_guard.wait(&status, WNOHANG), 0)
    << "non-ESRCH pidfd_open failure must preserve every captured Steam process";
  EXPECT_FALSE(proc::terminate_session_owned_steam_with_post_capture_enumeration_error_for_tests(
    steam_app, true, token, faulted_owned
  ));
  EXPECT_EQ(faulted_guard.wait(&status, WNOHANG), 0)
    << "post-capture proc enumeration failure must not authorize pre-cage signaling";
  EXPECT_EQ(faulted_control_guard.wait(&status, WNOHANG), 0)
    << "partial enumeration must preserve every captured Steam process";
  EXPECT_FALSE(proc::terminate_session_owned_steam_with_reused_pid_for_tests(
    steam_app, true, token, faulted_owned
  ));
  EXPECT_EQ(faulted_guard.wait(&status, WNOHANG), 0)
    << "an active Steam replacement at a reused PID must keep ownership capture incomplete";
  EXPECT_EQ(faulted_control_guard.wait(&status, WNOHANG), 0)
    << "reused-PID ambiguity must preserve other captured Steam processes";
  EXPECT_TRUE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  ));
  const auto faulted_wait = faulted_guard.wait(&status, WNOHANG);
  EXPECT_EQ(faulted_wait, faulted_owned);
  if (faulted_wait == 0) {
    EXPECT_EQ(faulted_guard.terminate_and_reap(&status), faulted_owned);
  }
  const auto control_wait = faulted_control_guard.wait(&status, WNOHANG);
  EXPECT_EQ(control_wait, faulted_control);
  if (control_wait == 0) {
    EXPECT_EQ(faulted_control_guard.terminate_and_reap(&status), faulted_control);
  }

  auto mirror_owned = spawn_steam_like(true);
  linux_child_guard_t mirror_guard {mirror_owned};
  ASSERT_GT(mirror_owned, 0);
  ASSERT_TRUE(wait_for_token(mirror_owned));
  config::video.linux_display.use_cage_compositor = true;
  EXPECT_FALSE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, false, token
  ));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(mirror_guard.wait(&status, WNOHANG), 0);
#else
  GTEST_SKIP() << "Linux-only immutable private Steam teardown wiring";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownHardKillsExactFallbackSetWithoutDestructorSignals) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "steam-root-first-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "MOUSE: P.I. For Hire";
  steam_app.source = "steam";
  steam_app.steam_appid = "2416450";

  int ready_pipe[2] {-1, -1};
  int event_pipe[2] {-1, -1};
  int helper_pid_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  ASSERT_EQ(pipe(event_pipe), 0);
  ASSERT_EQ(pipe(helper_pid_pipe), 0);

  const auto root = fork();
  ASSERT_NE(root, -1);
  if (root == 0) {
    close(ready_pipe[0]);
    close(event_pipe[0]);
    close(helper_pid_pipe[0]);
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);

    const auto helper_script =
      "import os, signal, time\n"
      "event_fd = " + std::to_string(event_pipe[1]) + "\n"
      "ready_fd = " + std::to_string(ready_pipe[1]) + "\n"
      "def on_term(signum, frame):\n"
      "    os.write(event_fd, b'H')\n"
      "def on_drain(signum, frame):\n"
      "    time.sleep(1.0)\n"
      "    os.write(event_fd, b'G')\n"
      "    raise SystemExit(0)\n"
      "signal.signal(signal.SIGTERM, on_term)\n"
      "signal.signal(signal.SIGUSR1, on_drain)\n"
      "os.write(ready_fd, b'H')\n"
      "while True:\n"
      "    signal.pause()\n";
    setenv("POLARIS_TEST_STEAM_HELPER_SCRIPT", helper_script.c_str(), 1);
    const auto root_script =
      std::string {"exec -a steamwebhelper python3 -c \"$POLARIS_TEST_STEAM_HELPER_SCRIPT\" & "} +
      "helper=$!; printf '%s\\n' \"$helper\" >&" + std::to_string(helper_pid_pipe[1]) + "; " +
      "trap 'printf R >&" + std::to_string(event_pipe[1]) +
      "; kill -USR1 \"$helper\"; exit 0' TERM; " +
      "printf R >&" + std::to_string(ready_pipe[1]) + "; " +
      "wait \"$helper\"";
    execl("/bin/bash", "/tmp/ubuntu12_32/steam", "-c", root_script.c_str(), nullptr);
    _exit(120);
  }
  linux_child_guard_t root_guard {root};

  close(ready_pipe[1]);
  close(event_pipe[1]);
  close(helper_pid_pipe[1]);
  std::string helper_pid_text;
  for (;;) {
    char digit = 0;
    ASSERT_EQ(read(helper_pid_pipe[0], &digit, 1), 1);
    if (digit == '\n') {
      break;
    }
    helper_pid_text.push_back(digit);
  }
  close(helper_pid_pipe[0]);
  const auto helper = static_cast<pid_t>(std::stol(helper_pid_text));
  ASSERT_GT(helper, 0);

  std::string ready_events;
  while (ready_events.size() < 2) {
    char event = 0;
    ASSERT_EQ(read(ready_pipe[0], &event, 1), 1);
    ready_events.push_back(event);
  }
  close(ready_pipe[0]);
  EXPECT_NE(ready_events.find('R'), std::string::npos);
  EXPECT_NE(ready_events.find('H'), std::string::npos);

  config::video.linux_display.use_cage_compositor = false;
  const bool terminated = proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  );
  if (!terminated) {
    (void) kill(root, SIGKILL);
    (void) kill(helper, SIGKILL);
    int ignored_status = 0;
    (void) root_guard.wait(&ignored_status, 0);
    close(event_pipe[0]);
    FAIL() << "production pre-cage Steam ownership capture unexpectedly refused the test graph";
    return;
  }

  int root_status = 0;
  ASSERT_EQ(root_guard.wait(&root_status, 0), root);
  ASSERT_TRUE(WIFSIGNALED(root_status));
  EXPECT_EQ(WTERMSIG(root_status), SIGKILL);

  std::string shutdown_events;
  for (;;) {
    char buffer[16];
    const auto bytes = read(event_pipe[0], buffer, sizeof(buffer));
    if (bytes > 0) {
      shutdown_events.append(buffer, static_cast<std::size_t>(bytes));
      continue;
    }
    ASSERT_EQ(bytes, 0);
    break;
  }
  close(event_pipe[0]);

  EXPECT_EQ(shutdown_events.find('R'), std::string::npos)
    << "fallback must not invoke the Steam client root destructor through SIGTERM";
  EXPECT_EQ(shutdown_events.find('G'), std::string::npos)
    << "fallback must not ask Steam helpers to drain through the crashing destructor path";
  EXPECT_EQ(shutdown_events.find('H'), std::string::npos)
    << "fallback must not deliver SIGTERM to exact private Steam helpers";
#else
  GTEST_SKIP() << "Linux-only private Steam process-graph teardown ordering";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownTreatsSteamScriptAsClientRoot) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "steam-script-root-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "Steam Big Picture";
  steam_app.source = "steam";

  const auto root = fork();
  ASSERT_NE(root, -1);
  if (root == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "/tmp/steam.sh", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t root_guard {root};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool ready = false;
  for (int attempt = 0; attempt < 40; ++attempt) {
    std::ifstream environ("/proc/" + std::to_string(root) + "/environ", std::ios::binary);
    std::ostringstream bytes;
    bytes << environ.rdbuf();
    if (bytes.str().find(expected) != std::string::npos) {
      ready = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(ready);

  config::video.linux_display.use_cage_compositor = false;
  EXPECT_TRUE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  ));

  int status = 0;
  const auto waited = root_guard.wait(&status, WNOHANG);
  EXPECT_EQ(waited, root);
  if (waited == 0) {
    EXPECT_EQ(root_guard.terminate_and_reap(&status), root);
  }
#else
  GTEST_SKIP() << "Linux-only private Steam script root classification";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownPrefersNativeClientOverSteamLauncher) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "native-steam-root-priority-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "MOUSE: P.I. For Hire";
  steam_app.source = "steam";
  steam_app.steam_appid = "2416450";

  auto spawn_owned = [&](const char *argv0) {
    const auto child = fork();
    EXPECT_NE(child, -1);
    if (child == 0) {
      setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      execl("/bin/sleep", argv0, "60", nullptr);
      _exit(127);
    }
    return child;
  };

  const auto native_root = spawn_owned("/tmp/ubuntu12_32/steam");
  linux_child_guard_t native_guard {native_root};
  const auto launcher = spawn_owned("steam");
  linux_child_guard_t launcher_guard {launcher};
  ASSERT_GT(native_root, 0);
  ASSERT_GT(launcher, 0);

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  auto wait_for_token = [&](pid_t pid) {
    for (int attempt = 0; attempt < 40; ++attempt) {
      std::ifstream environ("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      std::ostringstream bytes;
      bytes << environ.rdbuf();
      if (bytes.str().find(expected) != std::string::npos) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  };
  ASSERT_TRUE(wait_for_token(native_root));
  ASSERT_TRUE(wait_for_token(launcher));

  config::video.linux_display.use_cage_compositor = false;
  EXPECT_TRUE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  ));

  int status = 0;
  const auto native_wait = native_guard.wait(&status, WNOHANG);
  EXPECT_EQ(native_wait, native_root);
  if (native_wait == 0) {
    EXPECT_EQ(native_guard.terminate_and_reap(&status), native_root);
  }
  const auto launcher_wait = launcher_guard.wait(&status, WNOHANG);
  EXPECT_EQ(launcher_wait, launcher);
  if (launcher_wait == 0) {
    EXPECT_EQ(launcher_guard.terminate_and_reap(&status), launcher);
  }
#else
  GTEST_SKIP() << "Linux-only native Steam root priority";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownSelectsTopLevelLauncherFromLauncherTree) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "steam-launcher-tree-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "Steam Big Picture";
  steam_app.source = "steam";

  int child_pid_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(child_pid_pipe), 0);
  const auto launcher_root = fork();
  ASSERT_NE(launcher_root, -1);
  if (launcher_root == 0) {
    close(child_pid_pipe[0]);
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    const auto launcher_child = fork();
    if (launcher_child < 0) {
      _exit(120);
    }
    if (launcher_child == 0) {
      close(child_pid_pipe[1]);
      execl("/bin/sleep", "steam", "60", nullptr);
      _exit(121);
    }
    (void) write(child_pid_pipe[1], &launcher_child, sizeof(launcher_child));
    close(child_pid_pipe[1]);
    execl("/bin/sleep", "steam", "60", nullptr);
    _exit(122);
  }
  linux_child_guard_t root_guard {launcher_root};

  close(child_pid_pipe[1]);
  pid_t launcher_child = -1;
  ASSERT_EQ(read(child_pid_pipe[0], &launcher_child, sizeof(launcher_child)), sizeof(launcher_child));
  close(child_pid_pipe[0]);
  ASSERT_GT(launcher_child, 0);

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  auto wait_for_token = [&](pid_t pid) {
    for (int attempt = 0; attempt < 40; ++attempt) {
      std::ifstream environ("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      std::ostringstream bytes;
      bytes << environ.rdbuf();
      if (bytes.str().find(expected) != std::string::npos) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  };
  ASSERT_TRUE(wait_for_token(launcher_root));
  ASSERT_TRUE(wait_for_token(launcher_child));

  config::video.linux_display.use_cage_compositor = false;
  const bool terminated = proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  );
  if (!terminated) {
    (void) kill(launcher_child, SIGKILL);
  }
  EXPECT_TRUE(terminated);

  int status = 0;
  const auto root_wait = root_guard.wait(&status, WNOHANG);
  EXPECT_EQ(root_wait, launcher_root);
  if (root_wait == 0) {
    EXPECT_EQ(root_guard.terminate_and_reap(&status), launcher_root);
  }

  bool child_exited = false;
  for (int attempt = 0; attempt < 40; ++attempt) {
    std::ifstream status_file("/proc/" + std::to_string(launcher_child) + "/status");
    std::ostringstream status_bytes;
    status_bytes << status_file.rdbuf();
    if (!status_file || status_bytes.str().find("State:\tZ") != std::string::npos) {
      child_exited = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  if (!child_exited) {
    (void) kill(launcher_child, SIGKILL);
  }
  EXPECT_TRUE(child_exited);
#else
  GTEST_SKIP() << "Linux-only Steam launcher tree root selection";
#endif
}

TEST(ProcessRuntimeConfigTests, ProductionPreCageSteamTeardownTerminatesOnlyTheExactGenerationSteam) {
#ifdef __linux__
  linux_cage_compositor_guard_t config_guard;
  const std::string token = "mixed-production-wiring-generation";
  proc::ctx_t steam_app {};
  steam_app.name = "Steam Big Picture";
  steam_app.cmd = "steam -gamepadui";

  auto spawn_steam_like = [&](bool marked) {
    const auto child = fork();
    EXPECT_GE(child, 0);
    if (child == 0) {
      if (marked) {
        setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      } else {
        unsetenv("POLARIS_SESSION_INSTANCE_ID");
      }
      execl("/bin/sleep", "steam", "60", nullptr);
      _exit(127);
    }
    return child;
  };
  auto wait_for_steam_like = [&](pid_t pid, bool marked) {
    const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
    for (int attempt = 0; attempt < 40; ++attempt) {
      std::ifstream cmdline_file("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
      const std::string cmdline(
        (std::istreambuf_iterator<char>(cmdline_file)),
        std::istreambuf_iterator<char>()
      );
      std::ifstream environ_file("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      const std::string environ(
        (std::istreambuf_iterator<char>(environ_file)),
        std::istreambuf_iterator<char>()
      );
      const bool marker_matches = environ.find(expected) != std::string::npos;
      if (cmdline.starts_with(std::string("steam\0", 6)) && marker_matches == marked) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  };
  const auto owned = spawn_steam_like(true);
  linux_child_guard_t owned_guard {owned};
  const auto unowned = spawn_steam_like(false);
  linux_child_guard_t unowned_guard {unowned};
  ASSERT_GT(owned, 0);
  ASSERT_GT(unowned, 0);
  ASSERT_TRUE(wait_for_steam_like(owned, true));
  ASSERT_TRUE(wait_for_steam_like(unowned, false));

  // Desktop Steam still running does not block the teardown: exact-generation
  // ownership exists precisely so the session-owned client can be terminated
  // while the user's own Steam is left alone. The call still reports false,
  // because survivor cleanup stops as soon as it sees a client it does not own,
  // and the caller falls back to cage cleanup.
  EXPECT_FALSE(proc::terminate_session_owned_steam_before_cage_stop_for_tests(
    steam_app, true, token
  ));

  int owned_status = 0;
  pid_t owned_wait = 0;
  for (int attempt = 0; attempt < 40 && owned_wait == 0; ++attempt) {
    owned_wait = owned_guard.wait(&owned_status, WNOHANG);
    if (owned_wait == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  EXPECT_EQ(owned_wait, owned)
    << "the exact-generation Steam process must be terminated even under mixed ownership";

  int unowned_status = 0;
  const auto unowned_wait = unowned_guard.wait(&unowned_status, WNOHANG);
  EXPECT_EQ(unowned_wait, 0)
    << "the unowned desktop Steam process must never be terminated";

#else
  GTEST_SKIP() << "Linux-only mixed private/desktop Steam ownership";
#endif
}

TEST(ProcessRuntimeConfigTests, GamescopeCountsAsPrivateFamilyLaunch) {
#ifdef __linux__
  // labwc private stream: headless + cage.
  EXPECT_TRUE(proc::streaming_launch_requests_private_family(true, true, "headless_stream", ""));
  // Gamescope reaches its cage through the mode/runtime signal, not the cage
  // config flag, so it must still be classified private-family or its desktop
  // Steam drain/refuse policy never runs.
  EXPECT_TRUE(proc::streaming_launch_requests_private_family(false, false, "gamescope_stream", ""));
  EXPECT_TRUE(proc::streaming_launch_requests_private_family(false, false, "", "gamescope"));
  // Genuine desktop/mirror launches stay non-private.
  EXPECT_FALSE(proc::streaming_launch_requests_private_family(false, false, "desktop_display", ""));
  EXPECT_FALSE(proc::streaming_launch_requests_private_family(false, false, "host_virtual_display", ""));
#endif
}

TEST(ProcessRuntimeConfigTests, UnreadableEnvironLatchSparesPrivilegedDescendants) {
#ifdef __linux__
  // Steam's setuid sandbox helpers: EACCES on environ, root real uid,
  // descended from polaris. Unreadable AND unsignalable — they die with the
  // captured same-uid ancestors, so they must not wedge the teardown into
  // "retaining immutable cage generation" and 503s until restart.
  EXPECT_FALSE(proc::unreadable_environ_latches_capture_for_tests(EACCES, uid_t {0}, uid_t {1000}, true));
  EXPECT_FALSE(proc::unreadable_environ_latches_capture_for_tests(EACCES, uid_t {0}, uid_t {1000}, std::nullopt));
  // A same-uid process hiding its environ stays conservative: it may be a
  // session member the cleanup would otherwise leave running.
  EXPECT_TRUE(proc::unreadable_environ_latches_capture_for_tests(EACCES, uid_t {1000}, uid_t {1000}, true));
  // Unknown uid keeps the latch too.
  EXPECT_TRUE(proc::unreadable_environ_latches_capture_for_tests(EACCES, std::nullopt, uid_t {1000}, true));
  // Non-EACCES read failures on descendants keep the latch regardless of uid.
  EXPECT_TRUE(proc::unreadable_environ_latches_capture_for_tests(EIO, uid_t {0}, uid_t {1000}, true));
  // Non-descendants never latched and still do not.
  EXPECT_FALSE(proc::unreadable_environ_latches_capture_for_tests(EACCES, uid_t {1000}, uid_t {1000}, false));
#endif
}

TEST(ProcessRuntimeConfigTests, UnreadableEnvironRetryIsLimitedToKnownPolarisDescendants) {
#ifdef __linux__
  EXPECT_TRUE(proc::unreadable_environ_capture_failure_may_retry_for_tests(
    EACCES,
    uid_t {1000},
    uid_t {1000},
    true
  ));
  EXPECT_TRUE(proc::unreadable_environ_capture_failure_may_retry_for_tests(
    EIO,
    uid_t {1000},
    uid_t {1000},
    true
  ));
  EXPECT_FALSE(proc::unreadable_environ_capture_failure_may_retry_for_tests(
    EACCES,
    uid_t {0},
    uid_t {1000},
    true
  ));
  EXPECT_FALSE(proc::unreadable_environ_capture_failure_may_retry_for_tests(
    EACCES,
    uid_t {1000},
    uid_t {1000},
    std::nullopt
  ));
  EXPECT_FALSE(proc::unreadable_environ_capture_failure_may_retry_for_tests(
    EACCES,
    uid_t {1000},
    uid_t {1000},
    false
  ));
#else
  GTEST_SKIP() << "Linux-only unreadable environ retry policy";
#endif
}

TEST(ProcessRuntimeConfigTests, TheCheckAfterThePrivateCompositorStopsIsShort) {
  using namespace std::chrono_literals;
  // After the private app phase gave the app its exit timeout while its display was up, the sweep
  // after the compositor stops is a check, and anything it finds has no display left: two seconds,
  // so the lifecycle lock is not held for a second exit timeout.
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(true, true, 30s), 2000ms);
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(true, true, 5s), 2000ms);
  // Without the phase, the sweep is still what ends the app, and gives it the exit timeout,
  // at least 2 s and at most 30 s, as it always did.
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(true, false, 20s), 20000ms);
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(false, true, 20s), 20000ms);
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(false, false, 1s), 2000ms);
  EXPECT_EQ(proc::isolated_session_sweep_grace_for_tests(false, false, 90s), 30000ms);

  // The phase says it ran only once it has, and the generation cleanup reads that once.
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  const auto member_start = source.find("void proc_t::stop_private_session_apps_before_compositor(");
  const auto member_end = source.find("void proc_t::finalize_isolated_session_runtime(", member_start);
  ASSERT_NE(member_start, std::string::npos);
  ASSERT_NE(member_end, std::string::npos);
  const auto member = source.substr(member_start, member_end - member_start);
  const auto reset = member.find("_private_apps_stopped_before_compositor = false;");
  const auto first_return = member.find("return;");
  const auto phase = member.find("stop_private_session_apps(request);");
  const auto ran = member.find("_private_apps_stopped_before_compositor = true;");
  ASSERT_NE(reset, std::string::npos);
  ASSERT_NE(phase, std::string::npos);
  ASSERT_NE(ran, std::string::npos);
  EXPECT_LT(reset, first_return) << "every early return leaves it false";
  EXPECT_LT(phase, ran);
  const auto generation_start = source.find("void proc_t::terminate_isolated_session_generation()");
  const auto generation_sweep = source.find("terminate_isolated_session_processes(", generation_start);
  const auto generation_read = source.find("_private_apps_stopped_before_compositor = false;", generation_start);
  ASSERT_NE(generation_read, std::string::npos);
  EXPECT_LT(generation_read, source.find("if (!exact_cleanup_required)", generation_start))
    << "read before any return, so it never carries into a later teardown";
  EXPECT_LT(generation_read, generation_sweep);
}

TEST(ProcessRuntimeConfigTests, IsolatedSessionCleanupPolicyRetainsIncompleteCageGeneration) {
#ifdef __linux__
  EXPECT_TRUE(proc::isolated_session_generation_blocks_launch_for_tests(true, true));
  EXPECT_TRUE(proc::isolated_session_generation_blocks_launch_for_tests(true, false));
  EXPECT_TRUE(proc::isolated_session_generation_blocks_launch_for_tests(false, true));
  EXPECT_FALSE(proc::isolated_session_generation_blocks_launch_for_tests(false, false));

  EXPECT_TRUE(proc::isolated_session_requires_exact_generation_cleanup_for_tests(true, false, true));
  EXPECT_TRUE(proc::isolated_session_requires_exact_generation_cleanup_for_tests(false, true, false));
  EXPECT_FALSE(proc::isolated_session_requires_exact_generation_cleanup_for_tests(false, true, true));
  EXPECT_FALSE(proc::isolated_session_requires_exact_generation_cleanup_for_tests(false, false, true));
  EXPECT_FALSE(proc::isolated_session_requires_exact_generation_cleanup_for_tests(false, false, false));

  EXPECT_FALSE(proc::isolated_session_cleanup_resets_router_for_tests(true, true, false));
  EXPECT_FALSE(proc::isolated_session_cleanup_clears_state_for_tests(true, true, false));
  EXPECT_FALSE(proc::isolated_session_cleanup_resets_router_for_tests(true, false, true));
  EXPECT_FALSE(proc::isolated_session_cleanup_clears_state_for_tests(true, false, true));

  EXPECT_TRUE(proc::isolated_session_cleanup_resets_router_for_tests(true, true, true));
  EXPECT_TRUE(proc::isolated_session_cleanup_clears_state_for_tests(true, true, true));

  // A private labwc session's apps are stopped first and its compositor next, so the sweep after it
  // is a check and there is no router to reset. Only a Gamescope generation still has the sweep end
  // its runtime's clients and the router reset after it.
  EXPECT_TRUE(proc::isolated_session_stops_compositor_before_sweep_for_tests(true, false));
  EXPECT_FALSE(proc::isolated_session_stops_compositor_before_sweep_for_tests(true, true));
  EXPECT_FALSE(proc::isolated_session_stops_compositor_before_sweep_for_tests(false, false));

  // Mirror/non-cage launches still receive a generation token, but no cage state
  // is owned; teardown must clear that token without touching the cage router.
  EXPECT_FALSE(proc::isolated_session_cleanup_resets_router_for_tests(false, true, true));
  EXPECT_TRUE(proc::isolated_session_cleanup_clears_state_for_tests(false, true, true));

  EXPECT_FALSE(proc::isolated_session_uses_legacy_group_termination_for_tests(true, false));
  EXPECT_TRUE(proc::isolated_session_uses_legacy_group_termination_for_tests(false, false));
  EXPECT_FALSE(proc::isolated_session_uses_legacy_group_termination_for_tests(false, true));
  EXPECT_TRUE(proc::isolated_session_detaches_legacy_handles_for_tests(true));
  EXPECT_FALSE(proc::isolated_session_detaches_legacy_handles_for_tests(false));
#else
  GTEST_SKIP() << "Linux-only isolated session generation policy";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactReconnectCadenceNeedsAnAppliedLaunchOwnedOutput) {
#ifdef __linux__
  using proc::resolved_reconnect_cadence_allowed;

  EXPECT_TRUE(resolved_reconnect_cadence_allowed(false, 120000, 60000, false))
    << "desktop streams may change encoder cadence without changing an owned output";
  EXPECT_TRUE(resolved_reconnect_cadence_allowed(true, 60000, 60000, false))
    << "an unchanged exact target is already represented by the active generation";
  EXPECT_TRUE(resolved_reconnect_cadence_allowed(true, 120000, 60000, true))
    << "a surviving labwc output may change cadence when the route applies and reads it back";
  EXPECT_FALSE(resolved_reconnect_cadence_allowed(true, 120000, 60000, false))
    << "Host Virtual and Gamescope must not claim an unapplied cadence change";
#else
  GTEST_SKIP() << "Linux-only exact reconnect cadence policy";
#endif
}

TEST(ProcessRuntimeConfigTests, ExternalCageRouterResetDoesNotSignalLiveProcess) {
#ifdef __linux__
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  cage_display_router::reset_after_external_stop_for_tests(child);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "router reset must not signal or reap a live externally-owned process";
#else
  GTEST_SKIP() << "Linux-only cage router signal safety";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationCleanupLeavesUnownedControlProcessAlive) {
  const std::string token = "test-private-generation-4242";
  const auto spawn_sleep = [&](bool owned) {
    const auto child = fork();
    if (child == 0) {
      if (owned) {
        setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      } else {
        unsetenv("POLARIS_SESSION_INSTANCE_ID");
      }
      execl("/bin/sleep", "sleep", "60", static_cast<char *>(nullptr));
      _exit(127);
    }
    return child;
  };

  const auto owned = spawn_sleep(true);
  linux_child_guard_t owned_guard {owned};
  const auto control = spawn_sleep(false);
  linux_child_guard_t control_guard {control};
  if (owned <= 0 || control <= 0) {
    FAIL() << "failed to spawn exact-generation cleanup test children";
    return;
  }

  // Both children must finish exec before this ownership assertion. A control
  // child with a transient zero-byte environ is deliberately ambiguous to the
  // production sweep, even when the owned child's token is already readable.
  const auto sleep_environ = [](pid_t pid) -> std::optional<std::string> {
    const auto directory = "/proc/" + std::to_string(pid) + '/';
    std::ifstream comm_file(directory + "comm");
    std::string comm;
    if (!std::getline(comm_file, comm) || comm != "sleep") {
      return std::nullopt;
    }
    std::ifstream environ_file(directory + "environ", std::ios::binary);
    std::string environ((std::istreambuf_iterator<char>(environ_file)), std::istreambuf_iterator<char>());
    if (!environ_file.is_open() || environ.empty()) {
      return std::nullopt;
    }
    return environ;
  };
  bool children_ready = false;
  for (int i = 0; i < 40 && !children_ready; ++i) {
    const auto owned_environment = sleep_environ(owned);
    const auto control_environment = sleep_environ(control);
    children_ready = owned_environment && control_environment &&
                     owned_environment->find("POLARIS_SESSION_INSTANCE_ID=" + token + '\0') != std::string::npos &&
                     control_environment->find("POLARIS_SESSION_INSTANCE_ID=") == std::string::npos;
    if (!children_ready) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(children_ready) << "owned and control sleep children did not finish exec";

  // Unwind the child guards on refusal instead of blocking on sleep's 60s exit.
  ASSERT_TRUE(proc::terminate_exact_generation_processes_for_tests(token));

  int owned_status = 0;
  EXPECT_EQ(owned_guard.wait(&owned_status, 0), owned);
  EXPECT_TRUE(WIFSIGNALED(owned_status));

  int control_status = 0;
  EXPECT_EQ(control_guard.wait(&control_status, WNOHANG), 0)
    << "unowned control process must remain alive";
  EXPECT_EQ(control_guard.terminate_and_reap(&control_status), control);
}

TEST(ProcessRuntimeConfigTests, EpicPrivateSweepTakesATokenBearerOnlyInsideTheSessionCgroup) {
#ifdef __linux__
  // #582 finding 1. After the compositor stops, a private Epic session's exact sweep counts a
  // token-bearing process only inside the session's cgroup. One child stands for both shapes:
  // fenced on its own cgroup it is the session's; fenced on another it is an outsider handed the
  // token (systemd-run --user --unit=desktop-app --setenv=POLARIS_SESSION_INSTANCE_ID=...).
  const std::string token = "epic-private-cgroup-fence-582";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", static_cast<char *>(nullptr));
    _exit(127);
  }
  linux_child_guard_t guard {child};
  const auto directory = "/proc/" + std::to_string(child) + '/';
  bool ready = false;
  for (int i = 0; i < 40 && !ready; ++i) {
    std::ifstream environ_file(directory + "environ", std::ios::binary);
    const std::string environ((std::istreambuf_iterator<char>(environ_file)), std::istreambuf_iterator<char>());
    ready = environ.find("POLARIS_SESSION_INSTANCE_ID=" + token + '\0') != std::string::npos;
    if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(ready) << "the token-bearing child did not finish exec";
  std::ifstream cgroup_file(directory + "cgroup");
  std::string line, cgroup;
  while (std::getline(cgroup_file, line)) {
    if (line.rfind("0::", 0) == 0) cgroup = line.substr(3);
  }
  ASSERT_FALSE(cgroup.empty());

  int status = 0;
  // Outside the fence it is never captured or signalled, and the sweep is still complete.
  EXPECT_TRUE(proc::terminate_fenced_exact_generation_processes_for_tests(
    token, std::string {"/user.slice/user-1000.slice/user@1000.service/app.slice/desktop-app.service"}));
  EXPECT_EQ(guard.wait(&status, WNOHANG), 0) << "an outsider handed the token was signalled";
  // A fence that could not be read contains nothing.
  EXPECT_TRUE(proc::terminate_fenced_exact_generation_processes_for_tests(token, std::string {}));
  EXPECT_EQ(guard.wait(&status, WNOHANG), 0);
  // Inside the session's cgroup the same process is the session's, and the sweep ends it.
  EXPECT_TRUE(proc::terminate_fenced_exact_generation_processes_for_tests(token, cgroup));
  EXPECT_EQ(guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
  // The production fence is this process's own cgroup, or nothing at the root.
  EXPECT_EQ(proc::epic_private_session_cgroup_for_tests(), cgroup == "/" ? std::string {} : cgroup);
#else
  GTEST_SKIP() << "Linux-only exact-generation sweep";
#endif
}

TEST(ProcessRuntimeConfigTests, NonCageDetachedGenerationCleanupTerminatesExactChild) {
#ifdef __linux__
  const std::string token = "non-cage-detached-generation-cleanup";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);
  EXPECT_TRUE(proc::non_cage_detached_generation_cleanup_for_tests(token, child));

  int status = 0;
  errno = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), -1)
    << "non-cage detached exact-generation child was not reaped by cleanup";
  EXPECT_EQ(errno, ECHILD);
#else
  GTEST_SKIP() << "Linux-only detached generation cleanup";
#endif
}

TEST(ProcessRuntimeConfigTests, NonCageDetachedPartialLaunchFailureCleansPreviouslyTrackedChild) {
#ifdef __linux__
  const std::string token = "non-cage-detached-partial-launch-failure";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);
  EXPECT_TRUE(proc::non_cage_detached_partial_launch_cleanup_for_tests(token, child));

  int status = 0;
  errno = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), -1)
    << "partial detached-only launch failure left a previously tracked child alive or unreaped";
  EXPECT_EQ(errno, ECHILD);
#else
  GTEST_SKIP() << "Linux-only detached partial-launch cleanup";
#endif
}

TEST(ProcessRuntimeConfigTests, NonCageDetachedGenerationCleanupReapsAlreadyExitedDirectChild) {
#ifdef __linux__
  const std::string token = "non-cage-detached-already-exited";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    _exit(0);
  }
  linux_child_guard_t child_guard {child};

  const auto unrelated = fork();
  ASSERT_GE(unrelated, 0);
  if (unrelated == 0) {
    unsetenv("POLARIS_SESSION_INSTANCE_ID");
    _exit(0);
  }
  linux_child_guard_t unrelated_guard {unrelated};

  const auto zombie_visible_for = [](pid_t pid) {
    std::ifstream status_file("/proc/" + std::to_string(pid) + "/status");
    const std::string status(
      (std::istreambuf_iterator<char>(status_file)),
      std::istreambuf_iterator<char>()
    );
    return status.find("State:\tZ") != std::string::npos;
  };
  bool target_zombie_visible = false;
  bool unrelated_zombie_visible = false;
  for (int attempt = 0;
       attempt < 40 && (!target_zombie_visible || !unrelated_zombie_visible);
       ++attempt) {
    target_zombie_visible = zombie_visible_for(child);
    unrelated_zombie_visible = zombie_visible_for(unrelated);
    if (!target_zombie_visible || !unrelated_zombie_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(target_zombie_visible);
  ASSERT_TRUE(unrelated_zombie_visible);
  EXPECT_TRUE(proc::non_cage_detached_generation_cleanup_for_tests(token, child));

  int status = 0;
  errno = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), -1)
    << "already-exited detached direct child remained waitable after cleanup";
  EXPECT_EQ(errno, ECHILD);

  int unrelated_status = 0;
  EXPECT_EQ(unrelated_guard.wait(&unrelated_status, WNOHANG), unrelated)
    << "detached cleanup must not reap an unrelated exited direct child";
  EXPECT_TRUE(WIFEXITED(unrelated_status));
#else
  GTEST_SKIP() << "Linux-only detached generation zombie cleanup";
#endif
}

#ifdef __linux__
namespace {
  class HostVirtualOwnedShutdown: public testing::Test {
  protected:
    const std::string token = "hvd-owned-stop-252";
    pid_t child = -1;
    std::unique_ptr<linux_child_guard_t> child_guard;

    void SetUp() override {
      child = fork();
      ASSERT_GE(child, 0);
      if (child == 0) {
        setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
        execl("/bin/sleep", "sleep", "60", nullptr);
        _exit(127);
      }
      child_guard = std::make_unique<linux_child_guard_t>(child);
      const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
      bool token_visible = false;
      for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
        std::ifstream input("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
        const std::string environ(
          (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        token_visible = environ.find(expected) != std::string::npos;
        if (!token_visible) std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      ASSERT_TRUE(token_visible);
    }
  };
}

TEST_F(HostVirtualOwnedShutdown, FailedCaptureRetainsOutputAndExactLaunchContext) {
  const auto stopped = proc::host_virtual_shutdown_for_tests(token, child, true, false);
  ASSERT_TRUE(stopped.prepared);
  EXPECT_FALSE(stopped.authority_rejected);
  EXPECT_FALSE(stopped.stopped);
  EXPECT_FALSE(stopped.completion_idle);
  EXPECT_TRUE(stopped.output_retained);
  EXPECT_TRUE(stopped.generation_retained);
  EXPECT_TRUE(stopped.launch_owner_retained);
  EXPECT_TRUE(stopped.app_retained);
  EXPECT_TRUE(stopped.child_alive);
  EXPECT_EQ(stopped.destroy_calls, 0);
  EXPECT_EQ(stopped.revert_calls, 0);
}

TEST_F(HostVirtualOwnedShutdown, SameOwnerCanRetryAfterCaptureRecoversBeforeRemovingOutput) {
  const auto stopped = proc::host_virtual_shutdown_for_tests(token, child, true, true);
  ASSERT_TRUE(stopped.prepared);
  ASSERT_TRUE(stopped.child_alive);
  EXPECT_TRUE(stopped.retry_stopped);
  EXPECT_TRUE(stopped.retry_output_removed);
  EXPECT_TRUE(stopped.retry_context_retired);
  EXPECT_EQ(stopped.retry_destroy_calls, 1);
  EXPECT_TRUE(stopped.child_reaped_before_destroy);
}

TEST_F(HostVirtualOwnedShutdown, SuccessfulStopDrainsOwnedChildBeforeRemovingOutput) {
  const auto stopped = proc::host_virtual_shutdown_for_tests(token, child, false, false);
  ASSERT_TRUE(stopped.prepared);
  EXPECT_FALSE(stopped.authority_rejected);
  EXPECT_TRUE(stopped.stopped);
  EXPECT_TRUE(stopped.completion_idle);
  EXPECT_FALSE(stopped.child_alive);
  EXPECT_FALSE(stopped.output_retained);
  EXPECT_FALSE(stopped.generation_retained);
  EXPECT_FALSE(stopped.launch_owner_retained);
  EXPECT_FALSE(stopped.app_retained);
  EXPECT_EQ(stopped.destroy_calls, 1);
  EXPECT_TRUE(stopped.child_reaped_before_destroy);
}

TEST_F(HostVirtualOwnedShutdown, FailedOutputRemovalRetainsOwnerUntilSameOwnerRetrySucceeds) {
  const auto stopped = proc::host_virtual_shutdown_for_tests(token, child, false, true, false, true);
  ASSERT_TRUE(stopped.prepared);
  EXPECT_FALSE(stopped.authority_rejected);
  EXPECT_FALSE(stopped.stopped);
  EXPECT_FALSE(stopped.completion_idle);
  EXPECT_TRUE(stopped.output_retained);
  EXPECT_TRUE(stopped.generation_retained);
  EXPECT_TRUE(stopped.launch_owner_retained);
  EXPECT_TRUE(stopped.app_retained);
  EXPECT_FALSE(stopped.child_alive);
  EXPECT_EQ(stopped.destroy_calls, 1);
  EXPECT_EQ(stopped.revert_calls, 0);
  EXPECT_TRUE(stopped.retry_stopped);
  EXPECT_TRUE(stopped.retry_output_removed);
  EXPECT_TRUE(stopped.retry_context_retired);
  EXPECT_EQ(stopped.retry_destroy_calls, 2);
  EXPECT_TRUE(stopped.child_reaped_before_destroy);
}

TEST_F(HostVirtualOwnedShutdown, ForeignOwnerCannotStopChildOrRemoveOutput) {
  const auto stopped = proc::host_virtual_shutdown_for_tests(token, child, false, false, true);
  ASSERT_TRUE(stopped.prepared);
  EXPECT_TRUE(stopped.authority_rejected);
  EXPECT_FALSE(stopped.stopped);
  EXPECT_TRUE(stopped.child_alive);
  EXPECT_TRUE(stopped.output_retained);
  EXPECT_TRUE(stopped.generation_retained);
  EXPECT_TRUE(stopped.launch_owner_retained);
  EXPECT_TRUE(stopped.app_retained);
  EXPECT_EQ(stopped.destroy_calls, 0);
  EXPECT_EQ(stopped.revert_calls, 0);
}
#endif

TEST(ProcessRuntimeConfigTests, NonCageDetachedCaptureFailureRetainsGenerationAndSendsNoSignal) {
#ifdef __linux__
  const std::string token = "non-cage-detached-incomplete-capture";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);
  EXPECT_TRUE(
    proc::non_cage_detached_capture_failure_retains_generation_for_tests(token, child)
  );

  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "incomplete exact-generation capture must not signal the detached child";
  EXPECT_TRUE(proc::terminate_exact_generation_processes_for_tests(token));
  EXPECT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
#else
  GTEST_SKIP() << "Linux-only detached generation capture fault";
#endif
}

#ifdef __linux__
namespace {
  std::vector<pid_t> proc_children(pid_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid) + "/children");
    std::vector<pid_t> children;
    pid_t child = 0;
    while (in >> child) {
      children.push_back(child);
    }
    return children;
  }

  std::optional<std::size_t> environ_size(pid_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    if (!in) {
      return std::nullopt;
    }
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()).size();
  }

  bool contains_pid(const std::vector<pid_t> &pids, pid_t pid) {
    return std::find(pids.begin(), pids.end(), pid) != pids.end();
  }

  /**
   * A descendant whose environ reads as zero bytes for as long as it lives and whose comm is bwrap,
   * as Flatpak's outer bwrap is, without bwrap itself: a sleep started through a link named bwrap
   * with an empty environment.
   */
  struct zero_environ_bwrap_t {
    std::filesystem::path dir;
    pid_t pid = -1;

    zero_environ_bwrap_t() {
      dir = std::filesystem::temp_directory_path() / ("polaris-zero-environ-" + std::to_string(getpid()));
      std::filesystem::remove_all(dir);
      std::filesystem::create_directories(dir);
      std::filesystem::create_symlink("/bin/sleep", dir / "bwrap");
      const auto path = (dir / "bwrap").string();
      pid = fork();
      if (pid == 0) {
        char *empty[] = {nullptr};
        execle(path.c_str(), "bwrap", "30", static_cast<char *>(nullptr), empty);
        _exit(127);
      }
      for (int attempt = 0; attempt < 200 && pid > 0; ++attempt) {
        std::ifstream comm("/proc/" + std::to_string(pid) + "/comm");
        std::string name;
        std::getline(comm, name);
        if (name == "bwrap") {
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }

    ~zero_environ_bwrap_t() {
      if (pid > 0) {
        (void) kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
      }
      std::error_code ignored;
      std::filesystem::remove_all(dir, ignored);
    }
  };
}  // namespace

TEST(ProcessRuntimeConfigTests, ZeroByteEnvironFlatpakBwrapDescendantIsOwned) {
  // What `flatpak run` leaves under the session: an outer bwrap and a sandbox init whose environ
  // reads as zero bytes for as long as they live, and the app inside with the session token.
  const std::filesystem::path bwrap = "/usr/bin/bwrap";
  if (!std::filesystem::exists(bwrap)) {
    GTEST_SKIP() << "bwrap is not installed";
  }
  const std::string token = "zero-byte-environ-flatpak-bwrap-" + std::to_string(getpid());
  const auto outer = fork();
  ASSERT_GE(outer, 0);
  if (outer == 0) {
    char *empty[] = {nullptr};
    execle(
      bwrap.c_str(), "bwrap", "--unshare-pid", "--die-with-parent", "--ro-bind", "/", "/", "--dev", "/dev",
      "--setenv", "POLARIS_SESSION_INSTANCE_ID", token.c_str(), "/bin/sleep", "30", static_cast<char *>(nullptr), empty
    );
    _exit(127);
  }
  linux_child_guard_t outer_guard {outer};
  pid_t init = -1;
  pid_t app = -1;
  for (int attempt = 0; attempt < 300 && app <= 0; ++attempt) {
    const auto inits = proc_children(outer);
    if (!inits.empty()) {
      init = inits.front();
      const auto apps = proc_children(init);
      if (!apps.empty()) {
        std::ifstream comm("/proc/" + std::to_string(apps.front()) + "/comm");
        std::string name;
        std::getline(comm, name);
        if (name == "sleep") {
          app = apps.front();
        }
      }
    }
    if (app <= 0) {
      int status = 0;
      if (waitpid(outer, &status, WNOHANG) == outer) {
        outer_guard.reaped = true;
        GTEST_SKIP() << "bwrap could not make a pid namespace here";
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  ASSERT_GT(app, 0);
  ASSERT_EQ(environ_size(outer), std::optional<std::size_t> {0});
  ASSERT_EQ(environ_size(init), std::optional<std::size_t> {0});

  const auto recorded = proc::exact_generation_snapshot_for_tests(token, {outer, init});
  EXPECT_TRUE(recorded.capture_complete) << "the bwraps Flatpak records are accounted for, not ambiguous";
  EXPECT_TRUE(contains_pid(recorded.flatpak_sandboxes, outer));
  EXPECT_TRUE(contains_pid(recorded.flatpak_sandboxes, init));
  EXPECT_EQ(recorded.owned, (std::vector<pid_t> {app})) << "the app inside carries the token";
  EXPECT_TRUE(recorded.unattributed.empty());

  // The same processes without a Flatpak record still hold the capture, as they always did.
  const auto unrecorded = proc::exact_generation_snapshot_for_tests(token, {});
  EXPECT_FALSE(unrecorded.capture_complete);
  EXPECT_TRUE(contains_pid(unrecorded.unattributed, outer) || contains_pid(unrecorded.unattributed, init));
}

TEST(ProcessRuntimeConfigTests, ZeroByteEnvironNonFlatpakDescendantStillLatches) {
  zero_environ_bwrap_t process;
  ASSERT_GT(process.pid, 0);
  ASSERT_EQ(environ_size(process.pid), std::optional<std::size_t> {0});
  const auto snapshot = proc::exact_generation_snapshot_for_tests("zero-byte-environ-unrecorded", {});
  EXPECT_FALSE(snapshot.capture_complete) << "a zero-byte environ no Flatpak record names stays ambiguous";
  EXPECT_TRUE(snapshot.flatpak_sandboxes.empty());
  ASSERT_TRUE(contains_pid(snapshot.unattributed, process.pid));
  const auto at = std::find(snapshot.unattributed.begin(), snapshot.unattributed.end(), process.pid) - snapshot.unattributed.begin();
  EXPECT_NE(snapshot.reasons[static_cast<std::size_t>(at)].find("zero-byte environ"), std::string::npos)
    << snapshot.reasons[static_cast<std::size_t>(at)];
  EXPECT_EQ(kill(process.pid, 0), 0) << "an ambiguous process is never signalled";
}

TEST(ProcessRuntimeConfigTests, IncompleteCaptureListsUnattributedPids) {
  zero_environ_bwrap_t process;
  ASSERT_GT(process.pid, 0);
  test_log_capture_t log;
  EXPECT_FALSE(proc::terminate_exact_generation_processes_for_tests("incomplete-capture-names-its-cause"));
  const auto text = log.text();
  const auto line = "Warning: process: exact-generation capture could not attribute pid=" + std::to_string(process.pid) +
                    " comm=bwrap ppid=" + std::to_string(getpid()) + ": zero-byte environ";
  EXPECT_NE(text.find(line), std::string::npos) << text;
  EXPECT_EQ(kill(process.pid, 0), 0);
}

namespace {
  /// A private session's fence that no real process is in, so every test process is outside it,
  /// whatever cgroup the tests run in; the sweep's seam can place one inside. A fence of the test's
  /// own cgroup would not do: in a container that reads "/", which contains every path.
  const std::string private_session_cgroup = "/user.slice/user-1000.slice/user@1000.service/app.slice/polaris-epic-private-582.service";

  pid_t spawn_token_bearer(const std::string &token) {
    const auto child = fork();
    if (child == 0) {
      setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      execl("/bin/sleep", "sleep", "60", static_cast<char *>(nullptr));
      _exit(127);
    }
    return child;
  }

  /// Whether @p pid finished its exec and carries @p token.
  bool bears_token(pid_t pid, const std::string &token) {
    for (int i = 0; i < 40; ++i) {
      std::ifstream environ_file("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
      const std::string environ((std::istreambuf_iterator<char>(environ_file)), std::istreambuf_iterator<char>());
      if (environ.find("POLARIS_SESSION_INSTANCE_ID=" + token + '\0') != std::string::npos) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  }

  /// How many lines of @p log say the sweep left @p pid running outside the session.
  std::size_t outside_warnings(const std::string &log, pid_t pid) {
    const auto line = "Warning: process: left pid=" + std::to_string(pid) +
                      " running: it carries the session token outside the session's cgroup";
    std::size_t count = 0;
    for (auto at = log.find(line); at != std::string::npos; at = log.find(line, at + line.size())) {
      ++count;
    }
    return count;
  }
}  // namespace

TEST(ProcessRuntimeConfigTests, EpicPrivateSweepReportsAnOutsiderWhenNothingOfTheSessionRemains) {
  // #582 R1. A token bearer the fence leaves outside is left running, so the journal line is its
  // only record. With nothing of the session left, the sweep returns at once, and still names it.
  const std::string token = "epic-private-outsider-alone-582";
  linux_child_guard_t outsider {spawn_token_bearer(token)};
  ASSERT_GT(outsider.pid, 0);
  ASSERT_TRUE(bears_token(outsider.pid, token)) << "the token-bearing child did not finish exec";

  int status = 0;
  {
    test_log_capture_t log;
    const auto sweep = proc::exact_generation_sweep_for_tests(token, private_session_cgroup);
    EXPECT_TRUE(sweep.complete);
    EXPECT_TRUE(sweep.capture_complete);
    EXPECT_EQ(sweep.outside_session_cgroup, 1);
    EXPECT_EQ(outside_warnings(log.text(), outsider.pid), 1u) << log.text();
  }
  EXPECT_EQ(outsider.wait(&status, WNOHANG), 0) << "an outsider handed the token was signalled";

  // Unfenced, as Steam and every non-Epic session sweep, nothing is outside: the same process is
  // the session's and is ended, and nothing is reported.
  {
    test_log_capture_t log;
    const auto sweep = proc::exact_generation_sweep_for_tests(token, std::nullopt);
    EXPECT_TRUE(sweep.complete);
    EXPECT_EQ(sweep.outside_session_cgroup, 0);
    EXPECT_EQ(log.text().find("left pid="), std::string::npos) << log.text();
  }
  EXPECT_EQ(outsider.wait(&status, 0), outsider.pid);
  EXPECT_TRUE(WIFSIGNALED(status));
}

TEST(ProcessRuntimeConfigTests, EpicPrivateSweepReportsAnOutsiderOnceAfterItsFirstPassEndsTheSession) {
  // #582 R1. The first pass ends the session's process and the second finds only the outsider,
  // which both saw: one process, so one line.
  const std::string token = "epic-private-outsider-after-drain-582";
  linux_child_guard_t inside {spawn_token_bearer(token)};
  linux_child_guard_t outsider {spawn_token_bearer(token)};
  ASSERT_GT(inside.pid, 0);
  ASSERT_GT(outsider.pid, 0);
  ASSERT_TRUE(bears_token(inside.pid, token)) << "the session's child did not finish exec";
  ASSERT_TRUE(bears_token(outsider.pid, token)) << "the outsider did not finish exec";

  test_log_capture_t log;
  const auto sweep = proc::exact_generation_sweep_for_tests(token, private_session_cgroup, inside.pid);
  int status = 0;
  EXPECT_EQ(outsider.wait(&status, WNOHANG), 0) << "an outsider handed the token was signalled";
  EXPECT_EQ(sweep.outside_session_cgroup, 1);
  EXPECT_EQ(outside_warnings(log.text(), outsider.pid), 1u) << log.text();
  EXPECT_TRUE(sweep.capture_complete);
  // Only a complete sweep signalled the session's process; otherwise its guard ends it.
  ASSERT_TRUE(sweep.complete) << log.text();
  EXPECT_EQ(inside.wait(&status, 0), inside.pid);
  EXPECT_TRUE(WIFSIGNALED(status));
}

TEST(ProcessRuntimeConfigTests, EpicPrivateSweepReportsAnOutsiderWhenItsCaptureIsIncompleteOrOnlySandboxesRemain) {
  // #582 R1. The sweep's two early failures name the outsider too.
  const std::string token = "epic-private-outsider-incomplete-582";
  linux_child_guard_t outsider {spawn_token_bearer(token)};
  ASSERT_GT(outsider.pid, 0);
  ASSERT_TRUE(bears_token(outsider.pid, token)) << "the token-bearing child did not finish exec";
  zero_environ_bwrap_t unnamed;
  ASSERT_GT(unnamed.pid, 0);

  int status = 0;
  {
    // A zero-byte environ no Flatpak record names keeps the capture from completing.
    test_log_capture_t log;
    const auto sweep = proc::exact_generation_sweep_for_tests(token, private_session_cgroup);
    EXPECT_FALSE(sweep.complete);
    EXPECT_FALSE(sweep.capture_complete);
    EXPECT_EQ(sweep.outside_session_cgroup, 1);
    EXPECT_EQ(outside_warnings(log.text(), outsider.pid), 1u) << log.text();
  }
  EXPECT_EQ(outsider.wait(&status, WNOHANG), 0) << "an outsider handed the token was signalled";
  {
    // Recorded as a live Flatpak instance's bwrap, it is a sandbox nothing the token names is left to end.
    test_log_capture_t log;
    const auto sweep = proc::exact_generation_sweep_for_tests(token, private_session_cgroup, -1, {unnamed.pid});
    EXPECT_FALSE(sweep.complete);
    EXPECT_TRUE(sweep.capture_complete);
    EXPECT_TRUE(sweep.sandboxes_remained);
    EXPECT_EQ(sweep.outside_session_cgroup, 1);
    EXPECT_EQ(outside_warnings(log.text(), outsider.pid), 1u) << log.text();
  }
  EXPECT_EQ(outsider.wait(&status, WNOHANG), 0) << "an outsider handed the token was signalled";
  EXPECT_EQ(kill(unnamed.pid, 0), 0);
}
#endif

TEST(ProcessRuntimeConfigTests, ExactGenerationTransientCaptureFailureRetriesBeforeSignaling) {
#ifdef __linux__
  const std::string token = "transient-incomplete-generation-capture";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  EXPECT_TRUE(proc::exact_generation_transient_capture_failure_retries_for_tests(token, child));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
#else
  GTEST_SKIP() << "Linux-only transient exact-generation capture retry";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationPersistentCaptureFailureStillFailsClosed) {
#ifdef __linux__
  const std::string token = "persistent-incomplete-generation-capture";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  EXPECT_TRUE(proc::exact_generation_persistent_capture_failure_fails_closed_for_tests(token, child));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "persistent incomplete capture must not authorize exact-generation signaling";
#else
  GTEST_SKIP() << "Linux-only persistent exact-generation capture fault";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationMissingPostCaptureIdentityStillFailsClosed) {
#ifdef __linux__
  const std::string token = "missing-post-capture-identity";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  EXPECT_TRUE(proc::exact_generation_missing_post_capture_identity_fails_closed_for_tests(token, child));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "missing post-pidfd identity must not authorize exact-generation signaling";
#else
  GTEST_SKIP() << "Linux-only post-pidfd identity ambiguity";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationMixedTransientAndHardFailuresFailClosed) {
#ifdef __linux__
  const std::string token = "mixed-transient-hard-capture";
  const auto spawn_owned = [&]() {
    const auto child = fork();
    if (child == 0) {
      setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      execl("/bin/sleep", "sleep", "60", nullptr);
      _exit(127);
    }
    return child;
  };
  const auto transient = spawn_owned();
  ASSERT_GE(transient, 0);
  linux_child_guard_t transient_guard {transient};
  const auto hard = spawn_owned();
  ASSERT_GE(hard, 0);
  linux_child_guard_t hard_guard {hard};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  const auto visible = [&](pid_t pid) {
    std::ifstream environ_file("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    return environ.find(expected) != std::string::npos;
  };
  bool ready = false;
  for (int attempt = 0; attempt < 40 && !ready; ++attempt) {
    ready = visible(transient) && visible(hard);
    if (!ready) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(ready);

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_mixed_capture_failures_fail_closed_for_tests(
    token,
    transient,
    hard,
    capture_attempts
  ));
  EXPECT_EQ(capture_attempts, 1)
    << "a hard fault must dominate a simultaneous retryable fault without entering quiescence retries";
  int status = 0;
  EXPECT_EQ(transient_guard.wait(&status, WNOHANG), 0);
  EXPECT_EQ(hard_guard.wait(&status, WNOHANG), 0);
#else
  GTEST_SKIP() << "Linux-only mixed exact-generation capture faults";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationLivePostCaptureAmbiguityFailsClosedWithoutRetry) {
#ifdef __linux__
  const std::string token = "live-post-capture-ambiguity";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_live_post_capture_ambiguity_fails_closed_for_tests(
    token,
    child,
    capture_attempts
  ));
  EXPECT_EQ(capture_attempts, 1)
    << "a live pidfd with ambiguous post-capture ownership must fail closed before token loss can hide it";
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "a live ambiguous process must not be signaled or forgotten by a retry";
#else
  GTEST_SKIP() << "Linux-only live post-capture ambiguity";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationUnreadableLiveCandidateCannotDisappearAcrossRetry) {
#ifdef __linux__
  const std::string token = "unreadable-live-candidate";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_unreadable_candidate_cannot_disappear_for_tests(
    token,
    child,
    capture_attempts
  ));
  EXPECT_EQ(capture_attempts, 2)
    << "a live unreadable candidate must remain latched when a later scan cannot prove ownership";
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "an unreadable live candidate must not be signaled or forgotten";
#else
  GTEST_SKIP() << "Linux-only unreadable exact-generation ambiguity";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationMissingPreCaptureIdentityFailsClosedWithoutRetry) {
#ifdef __linux__
  const std::string token = "missing-pre-capture-identity";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_missing_pre_capture_identity_fails_closed_for_tests(
    token,
    child,
    capture_attempts
  ));
  EXPECT_EQ(capture_attempts, 1)
    << "a live process with unreadable pre-pidfd identity must fail closed without retry";
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "missing pre-pidfd identity must not authorize signaling";
#else
  GTEST_SKIP() << "Linux-only pre-pidfd identity ambiguity";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationOwnedCandidateSurvivesAnotherCandidatesRetry) {
#ifdef __linux__
  const std::string token = "owned-candidate-across-retry";
  const auto spawn_owned = [&]() {
    const auto child = fork();
    if (child == 0) {
      setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      execl("/bin/sleep", "sleep", "60", nullptr);
      _exit(127);
    }
    return child;
  };
  const auto owned = spawn_owned();
  ASSERT_GE(owned, 0);
  linux_child_guard_t owned_guard {owned};
  const auto transient = spawn_owned();
  ASSERT_GE(transient, 0);
  linux_child_guard_t transient_guard {transient};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  const auto visible = [&](pid_t pid) {
    std::ifstream environ_file("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    return environ.find(expected) != std::string::npos;
  };
  bool ready = false;
  for (int attempt = 0; attempt < 40 && !ready; ++attempt) {
    ready = visible(owned) && visible(transient);
    if (!ready) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(ready);

  const int owned_fd = static_cast<int>(syscall(SYS_pidfd_open, owned, 0));
  ASSERT_GE(owned_fd, 0);
  linux_fd_guard_t owned_pidfd {owned_fd};
  const int transient_fd = static_cast<int>(syscall(SYS_pidfd_open, transient, 0));
  ASSERT_GE(transient_fd, 0);
  linux_fd_guard_t transient_pidfd {transient_fd};

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_owned_candidate_survives_other_retry_for_tests(
    token,
    owned,
    transient,
    capture_attempts
  ));
  EXPECT_GE(capture_attempts, 2);
  const bool owned_exited = wait_for_pidfd_exit(owned_pidfd.fd, std::chrono::seconds(2));
  const bool transient_exited = wait_for_pidfd_exit(transient_pidfd.fd, std::chrono::seconds(2));
  EXPECT_TRUE(owned_exited) << "a previously proven owned pidfd must survive another candidate's retry";
  EXPECT_TRUE(transient_exited);
  if (owned_exited) {
    EXPECT_EQ(owned_guard.wait(nullptr, 0), owned);
  }
  if (transient_exited) {
    EXPECT_EQ(transient_guard.wait(nullptr, 0), transient);
  }
#else
  GTEST_SKIP() << "Linux-only exact-generation owned pidfd retention";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationPidfdEsrchRequiresCleanRescan) {
#ifdef __linux__
  const std::string token = "pidfd-esrch-clean-rescan";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  int capture_attempts = 0;
  EXPECT_TRUE(proc::exact_generation_pidfd_esrch_retries_for_tests(token, child, capture_attempts));
  EXPECT_GE(capture_attempts, 2)
    << "pidfd_open ESRCH after an exact-generation match must require a clean rescan";
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
#else
  GTEST_SKIP() << "Linux-only pidfd ESRCH recapture";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationCaptureFailureRetainsGenerationAndLeavesChildUnsignaled) {
#ifdef __linux__
  const std::string token = "forced-incomplete-generation-capture";
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  const auto expected = std::string("POLARIS_SESSION_INSTANCE_ID=") + token;
  bool token_visible = false;
  for (int attempt = 0; attempt < 40 && !token_visible; ++attempt) {
    std::ifstream environ_file("/proc/" + std::to_string(child) + "/environ", std::ios::binary);
    const std::string environ(
      (std::istreambuf_iterator<char>(environ_file)),
      std::istreambuf_iterator<char>()
    );
    token_visible = environ.find(expected) != std::string::npos;
    if (!token_visible) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  }
  ASSERT_TRUE(token_visible);

  EXPECT_TRUE(proc::isolated_session_capture_failure_retains_generation_for_tests(token, child));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "an incompletely captured exact-generation child must not be signaled";

  EXPECT_TRUE(proc::exact_generation_pidfd_open_error_fails_closed_for_tests(token, child));
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "non-ESRCH pidfd_open failure must not authorize exact-generation signaling";

  EXPECT_TRUE(proc::exact_generation_post_capture_enumeration_error_fails_closed_for_tests(token, child));
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "a post-capture proc enumeration error must fail before signaling captured children";

  EXPECT_TRUE(proc::exact_generation_reused_pid_fails_closed_for_tests(token, child));
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "a reused exact-generation PID must keep capture incomplete without signaling the replacement";

  EXPECT_TRUE(proc::terminate_exact_generation_processes_for_tests(token));
  EXPECT_EQ(child_guard.wait(&status, 0), child);
  EXPECT_TRUE(WIFSIGNALED(status));
#else
  GTEST_SKIP() << "Linux-only exact-generation capture fault propagation";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationUnreadableEnvironFailsClosedAndLeavesChildUnsignaled) {
#ifdef __linux__
  const std::string token = "unreadable-exact-generation-environ";
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    close(ready_pipe[0]);
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    if (prctl(PR_SET_DUMPABLE, 0) != 0) {
      _exit(126);
    }
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    close(ready_pipe[1]);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);

  const auto environ_path = "/proc/" + std::to_string(child) + "/environ";
  const int environ_fd = open(environ_path.c_str(), O_RDONLY | O_CLOEXEC);
  if (environ_fd >= 0) {
    close(environ_fd);
    GTEST_SKIP() << "Fixture reader can access a nondumpable child's environ";
  }
  ASSERT_TRUE(errno == EACCES || errno == EPERM)
    << "Fixture environment probe failed for a reason other than denied access";

  EXPECT_FALSE(proc::terminate_exact_generation_processes_for_tests(token));
  EXPECT_TRUE(proc::exact_generation_unknown_ancestry_fails_closed_for_tests(token, child));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "an unreadable same-UID process must not be silently excluded or signaled";
#else
  GTEST_SKIP() << "Linux-only unreadable exact-generation environ handling";
#endif
}

TEST(ProcessRuntimeConfigTests, ExactGenerationProcEnumerationErrorFailsClosedAndLeavesChildUnsignaled) {
#ifdef __linux__
  const std::string token = "private-steam-enumeration-error-test";
  int ready_pipe[2] {-1, -1};
  ASSERT_EQ(pipe(ready_pipe), 0);
  const auto child = fork();
  ASSERT_NE(child, -1);
  if (child == 0) {
    close(ready_pipe[0]);
    setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
    const char ready = '1';
    (void) write(ready_pipe[1], &ready, 1);
    close(ready_pipe[1]);
    for (;;) pause();
  }
  linux_child_guard_t child_guard {child};

  close(ready_pipe[1]);
  char ready = 0;
  ASSERT_EQ(read(ready_pipe[0], &ready, 1), 1);
  close(ready_pipe[0]);

  EXPECT_TRUE(proc::exact_generation_proc_enumeration_error_fails_closed_for_tests(token));
  int status = 0;
  EXPECT_EQ(child_guard.wait(&status, WNOHANG), 0)
    << "enumeration failure must never authorize signals";
#else
  GTEST_SKIP() << "Linux-only exact-generation /proc enumeration handling";
#endif
}

TEST(ProcessRuntimeConfigTests, SessionOwnedSteamUsesExactGenerationPidfdsBeforeImmutableCageCleanup) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto cage_source = read_source_file_for_contract("src/platform/linux/cage_display_router.cpp");
  ASSERT_FALSE(source.empty());
  ASSERT_FALSE(cage_source.empty());

  const auto implementation_start = source.find("bool terminate_session_owned_steam_before_cage_stop_impl(");
  const auto implementation_end = source.find("bool is_active_desktop_steam_client_process(", implementation_start);
  const auto helper_start = source.find("bool proc_t::terminate_session_owned_steam_before_cage_stop(");
  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  const auto terminate_end = source.find("bool proc_t::reload_configuration_from_file", terminate_start);
  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto execute_end = source.find("int proc_t::running()", execute_start);
  ASSERT_NE(implementation_start, std::string::npos);
  ASSERT_NE(implementation_end, std::string::npos);
  ASSERT_NE(helper_start, std::string::npos);
  ASSERT_NE(terminate_start, std::string::npos);
  ASSERT_NE(terminate_end, std::string::npos);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(execute_end, std::string::npos);
  ASSERT_LT(helper_start, terminate_start);

  const auto implementation = source.substr(
    implementation_start, implementation_end - implementation_start
  );
  const auto helper = source.substr(helper_start, terminate_start - helper_start);
  EXPECT_NE(helper.find("terminate_session_owned_steam_before_cage_stop_impl("), std::string::npos);
  EXPECT_NE(helper.find("_app"), std::string::npos);
  EXPECT_NE(helper.find("_session_used_cage_compositor"), std::string::npos);
  EXPECT_NE(helper.find("_session_instance_id"), std::string::npos);
  const auto ownership_scan = implementation.find("steam_client_ownership_snapshot(session_instance_id)");
  const auto immutable_cage_gate = implementation.find("session_owned_cage");
  const auto generation_gate = implementation.find("session_instance_id.empty()");
  const auto capture_gate = implementation.find("ownership.capture_complete");
  const auto mixed_ownership_gate = implementation.find("ownership.unowned.empty()");
  const auto pidfd_termination = implementation.find("kill_private_steam_pidfds_immediately(");
  ASSERT_NE(ownership_scan, std::string::npos);
  ASSERT_NE(immutable_cage_gate, std::string::npos);
  ASSERT_NE(generation_gate, std::string::npos);
  ASSERT_NE(capture_gate, std::string::npos);
  ASSERT_NE(mixed_ownership_gate, std::string::npos);
  ASSERT_NE(pidfd_termination, std::string::npos);
  EXPECT_LT(ownership_scan, capture_gate);
  EXPECT_LT(capture_gate, pidfd_termination);
  EXPECT_LT(mixed_ownership_gate, pidfd_termination);
  EXPECT_EQ(implementation.find("terminate_pidfds(ownership"), std::string::npos);
  EXPECT_EQ(implementation.find("config::video.linux_display.use_cage_compositor"), std::string::npos);
  EXPECT_EQ(implementation.find("cage_display_router::is_running()"), std::string::npos);
  EXPECT_EQ(implementation.find("platf::run_command("), std::string::npos);
  EXPECT_EQ(implementation.find("_env"), std::string::npos);
  EXPECT_EQ(implementation.find("child.wait"), std::string::npos);
  EXPECT_EQ(implementation.find("steam -shutdown"), std::string::npos);

  EXPECT_NE(source.find("SYS_pidfd_open"), std::string::npos);
  EXPECT_NE(source.find("SYS_pidfd_send_signal"), std::string::npos);
  EXPECT_NE(source.find("poll("), std::string::npos);
  EXPECT_NE(source.find("proc_environ_contains_exact_entry("), std::string::npos);
  const auto exact_generation_completion = source.find("return final_snapshot.capture_complete &&");
  ASSERT_NE(exact_generation_completion, std::string::npos);
  const auto exact_generation_completion_contract = source.substr(exact_generation_completion, 220);
  EXPECT_NE(
    exact_generation_completion_contract.find("final_snapshot.owned.empty()"),
    std::string::npos
  );
  EXPECT_NE(
    exact_generation_completion_contract.find("direct_child_reap_complete"),
    std::string::npos
  );
  EXPECT_NE(source.find("reap_exited_direct_children("), std::string::npos);
  EXPECT_NE(source.find("waitid(P_PIDFD"), std::string::npos);
  EXPECT_EQ(source.find("waitpid(handle.pid"), std::string::npos);
  EXPECT_EQ(source.find("proc_environ_contains_isolated_session_marker("), std::string::npos);

  const auto execute = source.substr(execute_start, execute_end - execute_start);
  const auto refuse_stale_generation = execute.find(
    "refusing launch while an incompletely cleaned isolated session generation remains"
  );
  const auto generate_instance = execute.find("_session_instance_id = generate_session_token()");
  const auto inject_instance = execute.find("set_child_only_session_env_var(");
  const auto start_cage = execute.find("start_cage_with_runtime_fallback(");
  const auto remember_cage = execute.find("_session_used_cage_compositor = true", start_cage);
  ASSERT_NE(refuse_stale_generation, std::string::npos);
  EXPECT_NE(
    execute.find("isolated_session_generation_blocks_launch("),
    std::string::npos
  );
  EXPECT_NE(
    execute.find("retained_session_owned_cage || _detached_child_authority_complete"),
    std::string::npos
  );
  ASSERT_NE(generate_instance, std::string::npos);
  ASSERT_NE(inject_instance, std::string::npos);
  ASSERT_NE(start_cage, std::string::npos);
  ASSERT_NE(remember_cage, std::string::npos);
  EXPECT_LT(refuse_stale_generation, generate_instance);
  EXPECT_LT(generate_instance, inject_instance);
  EXPECT_LT(inject_instance, start_cage);
  EXPECT_LT(start_cage, remember_cage);

  const auto detached_only_gate = execute.find("const bool detached_only = !_app.detached.empty() && _app.cmd.empty()");
  const auto retain_detached_pidfd = execute.find("_detached_child_pidfds.emplace_back", detached_only_gate);
  const auto detach_child = execute.find("child.detach()", retain_detached_pidfd);
  ASSERT_NE(detached_only_gate, std::string::npos);
  ASSERT_NE(retain_detached_pidfd, std::string::npos);
  ASSERT_NE(detach_child, std::string::npos);
  EXPECT_LT(detached_only_gate, retain_detached_pidfd);
  EXPECT_LT(retain_detached_pidfd, detach_child);

  const auto pidfd_authority_failure = execute.find("could not retain pidfd authority for detached-only child");
  const auto pidfd_authority_return = execute.find("return launch_failure::refuse(503, \"child_tracking_failed\"", pidfd_authority_failure);
  ASSERT_NE(pidfd_authority_failure, std::string::npos);
  ASSERT_NE(pidfd_authority_return, std::string::npos);
  const auto pidfd_failure_cleanup = execute.substr(
    pidfd_authority_failure,
    pidfd_authority_return - pidfd_authority_failure
  );
  EXPECT_NE(pidfd_failure_cleanup.find("WNOHANG"), std::string::npos);
  EXPECT_NE(pidfd_failure_cleanup.find("reap_deadline"), std::string::npos);
  EXPECT_NE(
    pidfd_failure_cleanup.find("_detached_child_authority_complete = false"),
    std::string::npos
  );
  EXPECT_EQ(pidfd_failure_cleanup.find("waitpid(child_pid, &status, 0)"), std::string::npos);
  EXPECT_NE(
    pidfd_failure_cleanup.find("cleanup_tracked_detached_children_after_launch_failure();"),
    std::string::npos
  );
  EXPECT_NE(
    pidfd_failure_cleanup.find("terminate_isolated_session_generation();"),
    std::string::npos
  );

  const auto tracked_reaper_start = source.find("bool reap_tracked_detached_children(");
  const auto tracked_reaper_end = source.find("bool proc_pid_dir_name(", tracked_reaper_start);
  ASSERT_NE(tracked_reaper_start, std::string::npos);
  ASSERT_NE(tracked_reaper_end, std::string::npos);
  const auto tracked_reaper = source.substr(
    tracked_reaper_start,
    tracked_reaper_end - tracked_reaper_start
  );
  EXPECT_NE(tracked_reaper.find("waitid(P_PIDFD"), std::string::npos);
  EXPECT_EQ(tracked_reaper.find("waitpid(-1"), std::string::npos);

  EXPECT_EQ(execute.find("terminate_isolated_session_processes(\"before launching"), std::string::npos);
  const auto environment_start = cage_source.find("labwc_process_environment(bool headless");
  const auto environment_end = cage_source.find("return result;", environment_start);
  ASSERT_NE(environment_start, std::string::npos);
  ASSERT_NE(environment_end, std::string::npos);
  const auto child_environment = cage_source.substr(environment_start, environment_end - environment_start);
  EXPECT_NE(child_environment.find("environment[\"POLARIS_SESSION_INSTANCE_ID\"] = session_instance_id"), std::string::npos);
  EXPECT_NE(cage_source.find("posix_spawn(&pid, \"/proc/self/exe\", &actions, &attributes, argv.data(), environment.data())"), std::string::npos);
  EXPECT_EQ(cage_source.find("setenv(\"POLARIS_SESSION_INSTANCE_ID\""), std::string::npos);
  const auto fail_guard_start = execute.find("auto fg = util::fail_guard(");
  const auto fail_guard_end = execute.find("if (!app.gamepad.empty()", fail_guard_start);
  ASSERT_NE(fail_guard_start, std::string::npos);
  ASSERT_NE(fail_guard_end, std::string::npos);
  const auto fail_guard = execute.substr(fail_guard_start, fail_guard_end - fail_guard_start);
  EXPECT_EQ(fail_guard.find("cage_display_router::stop();"), std::string::npos)
    << "execute failure cleanup must not bypass exact-generation pidfd cleanup";

  const auto terminate = source.substr(terminate_start, terminate_end - terminate_start);
  const auto terminate_private_steam = terminate.find("terminate_session_owned_steam_before_cage_stop(");
  const auto terminate_attached = terminate.find("terminate_gamescope_attached_session_clients(");
  const auto attached_failure_barrier = terminate.find("refusing all later teardown because exact Gamescope ancestry closure was incomplete");
  const auto terminate_generation = terminate.find("terminate_isolated_session_generation();");
  const auto terminate_main = terminate.find("terminate_process_group(");
  const auto legacy_group_gate = terminate.find(
    "isolated_session_uses_legacy_group_termination("
  );
  const auto legacy_detach_gate = terminate.find(
    "isolated_session_detaches_legacy_handles("
  );
  const auto detach_legacy_child = terminate.find("_process.detach();");
  const auto detach_legacy_group = terminate.find("_process_group.detach();");
  const auto clear_legacy_child = terminate.find("_process = boost::process::v1::child();");
  const auto immutable_undo_guard = terminate.find("_session_used_cage_compositor", clear_legacy_child);
  const auto finish_generation = terminate.find("finish_isolated_session_generation_cleanup();");
  ASSERT_NE(terminate_private_steam, std::string::npos);
  ASSERT_NE(terminate_attached, std::string::npos);
  ASSERT_NE(attached_failure_barrier, std::string::npos);
  ASSERT_NE(terminate_generation, std::string::npos);
  ASSERT_NE(terminate_main, std::string::npos);
  ASSERT_NE(legacy_group_gate, std::string::npos);
  ASSERT_NE(legacy_detach_gate, std::string::npos);
  ASSERT_NE(detach_legacy_child, std::string::npos);
  ASSERT_NE(detach_legacy_group, std::string::npos);
  ASSERT_NE(clear_legacy_child, std::string::npos);
  ASSERT_NE(immutable_undo_guard, std::string::npos);
  ASSERT_NE(finish_generation, std::string::npos);
  EXPECT_LT(terminate_attached, attached_failure_barrier);
  EXPECT_LT(attached_failure_barrier, terminate_private_steam);
  EXPECT_LT(terminate_private_steam, terminate_generation);
  const auto terminate_private_apps = terminate.find("stop_private_session_apps_before_compositor(immediate);");
  ASSERT_NE(terminate_private_apps, std::string::npos);
  EXPECT_LT(terminate_private_steam, terminate_private_apps);
  EXPECT_LT(terminate_private_apps, terminate_generation)
    << "a private session's apps stop while its compositor is still up";
  EXPECT_NE(source.find("_session_used_gamescope_runtime = gamescope_stream_session;"), std::string::npos);
  EXPECT_NE(terminate.find("_session_used_gamescope_runtime"), std::string::npos);
  EXPECT_NE(source.find("const bool prior_cleanup_complete = _exact_generation_cleanup_complete;"), std::string::npos);
  const auto cleanup_completion_chain = source.find(
    "_exact_generation_cleanup_complete = prior_cleanup_complete &&"
  );
  ASSERT_NE(cleanup_completion_chain, std::string::npos);
  const auto cleanup_completion_contract = source.substr(cleanup_completion_chain, 260);
  EXPECT_NE(cleanup_completion_contract.find("isolated_cleanup_complete"), std::string::npos);
  EXPECT_NE(cleanup_completion_contract.find("detached_authority_complete"), std::string::npos);
  EXPECT_LT(terminate_generation, terminate_main);
  EXPECT_LT(terminate_generation, legacy_group_gate);
  EXPECT_LT(legacy_group_gate, legacy_detach_gate);
  EXPECT_LT(legacy_detach_gate, detach_legacy_child);
  EXPECT_LT(detach_legacy_child, detach_legacy_group);
  EXPECT_LT(detach_legacy_group, clear_legacy_child);
  EXPECT_LT(clear_legacy_child, immutable_undo_guard);
  EXPECT_LT(immutable_undo_guard, finish_generation);
  // terminate_impl may narrow captured completeness as later teardown stages
  // report, but it must never widen it: assigning a literal, or anything that is
  // not the flag ANDed with a fresh result, would let an incomplete generation
  // present itself as clean.
  for (std::size_t pos = terminate.find("_exact_generation_cleanup_complete =");
       pos != std::string::npos;
       pos = terminate.find("_exact_generation_cleanup_complete =", pos + 1)) {
    const auto statement_end = terminate.find(';', pos);
    ASSERT_NE(statement_end, std::string::npos);
    const auto assignment = collapse_whitespace(terminate.substr(pos, statement_end - pos));
    EXPECT_TRUE(assignment.starts_with("_exact_generation_cleanup_complete = _exact_generation_cleanup_complete &&"))
      << "terminate_impl must only narrow captured completeness, found: " << assignment;
  }
  EXPECT_EQ(terminate.find("_exact_generation_cleanup_complete = true"), std::string::npos)
    << "terminate_impl must not be able to replace captured completeness with a literal";

  const auto generation_cleanup_start = source.find("void proc_t::terminate_isolated_session_generation()");
  const auto runtime_finalize_start = source.find("void proc_t::finalize_isolated_session_runtime(");
  const auto generation_finish_start = source.find("void proc_t::finish_isolated_session_generation_cleanup()");
  const auto generation_finish_end = source.find("#endif", generation_finish_start);
  ASSERT_NE(runtime_finalize_start, std::string::npos);
  ASSERT_NE(generation_cleanup_start, std::string::npos);
  ASSERT_NE(generation_finish_start, std::string::npos);
  ASSERT_NE(generation_finish_end, std::string::npos);
  ASSERT_LT(runtime_finalize_start, generation_cleanup_start);
  const auto runtime_finalize = source.substr(
    runtime_finalize_start,
    generation_cleanup_start - runtime_finalize_start
  );
  const auto normalized_runtime_finalize = collapse_whitespace(runtime_finalize);
  const auto generation_cleanup = source.substr(
    generation_cleanup_start,
    generation_finish_start - generation_cleanup_start
  );
  const auto generation_finish = source.substr(
    generation_finish_start,
    generation_finish_end - generation_finish_start
  );
  const auto cleanup_result = generation_cleanup.find(
    "const bool isolated_cleanup_complete = terminate_isolated_session_processes("
  );
  const auto cleanup_success_gate = generation_cleanup.find("isolated_session_cleanup_resets_router(");
  const auto reset_runtime = generation_cleanup.find("finalize_isolated_session_runtime(true)");
  const auto retain_generation = generation_cleanup.find(
    "retaining immutable cage generation because exact-generation cleanup was incomplete"
  );
  // The Gamescope generation's retention branch still stops its runtime rather than orphan it.
  const auto stop_runtime = generation_cleanup.find("finalize_isolated_session_runtime(false)", retain_generation);
  // A labwc generation stops its compositor before the sweep, which is then a check, and keeps the
  // generation when that check is incomplete.
  const auto compositor_first_gate = generation_cleanup.find("isolated_session_stops_compositor_before_sweep(");
  const auto compositor_first_stop = generation_cleanup.find("finalize_isolated_session_runtime(false)", compositor_first_gate);
  const auto compositor_first_retain = generation_cleanup.find(
    "retaining immutable cage generation after its compositor stopped, because exact-generation cleanup was incomplete"
  );
  ASSERT_NE(compositor_first_gate, std::string::npos);
  ASSERT_NE(compositor_first_stop, std::string::npos);
  ASSERT_NE(compositor_first_retain, std::string::npos);
  EXPECT_LT(compositor_first_gate, compositor_first_stop);
  EXPECT_LT(compositor_first_stop, cleanup_result) << "the compositor stops before the sweep that checks";
  EXPECT_LT(cleanup_result, compositor_first_retain);
  EXPECT_LT(compositor_first_retain, cleanup_success_gate)
    << "a labwc generation returns before the Gamescope router reset";
  const auto cleanup_clear_gate = generation_finish.find("isolated_session_cleanup_clears_state(");
  const auto clear_generation = generation_finish.find("_session_instance_id.clear()");
  ASSERT_NE(cleanup_result, std::string::npos);
  ASSERT_NE(cleanup_success_gate, std::string::npos);
  ASSERT_NE(reset_runtime, std::string::npos);
  ASSERT_NE(retain_generation, std::string::npos);
  ASSERT_NE(stop_runtime, std::string::npos)
    << "the retention branch must stop the immutable launch runtime rather than orphan it";
  ASSERT_NE(cleanup_clear_gate, std::string::npos);
  ASSERT_NE(clear_generation, std::string::npos);
  EXPECT_LT(cleanup_result, cleanup_success_gate);
  EXPECT_LT(cleanup_success_gate, reset_runtime);
  EXPECT_LT(reset_runtime, retain_generation);
  EXPECT_LT(retain_generation, stop_runtime)
    << "the runtime stop belongs on the retention branch, after the retention "
       "decision is logged";
  EXPECT_LT(cleanup_clear_gate, clear_generation);

  const auto gamescope_branch = normalized_runtime_finalize.find("if (_session_used_gamescope_runtime)");
  const auto gamescope_acquire = normalized_runtime_finalize.find(
    "stream_runtime::acquire(",
    gamescope_branch
  );
  const auto gamescope_kind = normalized_runtime_finalize.find(
    "stream_path::runtime_kind_e::GAMESCOPE",
    gamescope_acquire
  );
  const auto gamescope_acquire_end = normalized_runtime_finalize.find(");", gamescope_kind);
  const auto gamescope_stop = normalized_runtime_finalize.find(
    "gamescope_runtime->stop()",
    gamescope_acquire_end
  );
  const auto gamescope_return = normalized_runtime_finalize.find("return;", gamescope_stop);
  const auto reset_labwc = normalized_runtime_finalize.find(
    "stream_runtime::labwc::reset_after_external_stop()",
    gamescope_return
  );
  const auto stop_labwc = normalized_runtime_finalize.find("stream_runtime::labwc::stop()", reset_labwc);
  ASSERT_NE(gamescope_branch, std::string::npos);
  ASSERT_NE(gamescope_acquire, std::string::npos);
  ASSERT_NE(gamescope_kind, std::string::npos);
  ASSERT_NE(gamescope_acquire_end, std::string::npos);
  ASSERT_NE(gamescope_stop, std::string::npos);
  ASSERT_NE(gamescope_return, std::string::npos);
  ASSERT_NE(reset_labwc, std::string::npos);
  ASSERT_NE(stop_labwc, std::string::npos);
  EXPECT_LT(gamescope_branch, gamescope_acquire);
  EXPECT_LT(gamescope_acquire, gamescope_kind);
  EXPECT_LT(gamescope_kind, gamescope_acquire_end);
  EXPECT_LT(gamescope_acquire_end, gamescope_stop);
  EXPECT_LT(gamescope_stop, gamescope_return);
  EXPECT_LT(gamescope_return, reset_labwc)
    << "the Gamescope branch must return before any labwc lifecycle call";
  EXPECT_LT(reset_labwc, stop_labwc);

  const auto retained_generation_reaped = execute.find(
    "process: reaped a retained isolated session generation at launch"
  );
  const auto retained_runtime_finalize = execute.find(
    "finalize_isolated_session_runtime(true)",
    retained_generation_reaped
  );
  const auto retained_runtime_flag_clear = execute.find(
    "_session_used_gamescope_runtime = false",
    retained_runtime_finalize
  );
  ASSERT_NE(retained_generation_reaped, std::string::npos);
  ASSERT_NE(retained_runtime_finalize, std::string::npos);
  ASSERT_NE(retained_runtime_flag_clear, std::string::npos);
  EXPECT_LT(retained_generation_reaped, retained_runtime_finalize);
  EXPECT_LT(retained_runtime_finalize, retained_runtime_flag_clear)
    << "retained cleanup must dispatch through immutable runtime identity before clearing it";

  EXPECT_EQ(generation_cleanup.find("stream_runtime::labwc::reset_after_external_stop()"), std::string::npos);
  EXPECT_EQ(generation_cleanup.find("stream_runtime::labwc::stop()"), std::string::npos);
  EXPECT_EQ(terminate.find("config::video.linux_display.use_cage_compositor"), std::string::npos);
  EXPECT_EQ(terminate.find("cage_display_router::stop()"), std::string::npos);
  EXPECT_EQ(terminate.find("terminate_steam_app_processes("), std::string::npos);
  EXPECT_EQ(terminate.find("settle_isolated_browser_stream_steam_cleanup("), std::string::npos);

  const auto reset_start = cage_source.find("void reset_after_external_stop()");
  const auto reset_end = cage_source.find("bool is_running()", reset_start);
  ASSERT_NE(reset_start, std::string::npos);
  ASSERT_NE(reset_end, std::string::npos);
  const auto reset = cage_source.substr(reset_start, reset_end - reset_start);
  EXPECT_NE(reset.find("waitpid("), std::string::npos);
  EXPECT_NE(reset.find("WNOHANG"), std::string::npos);
  EXPECT_EQ(reset.find("kill("), std::string::npos);
  EXPECT_EQ(reset.find("SIGTERM"), std::string::npos);
  EXPECT_EQ(reset.find("SIGKILL"), std::string::npos);
}


TEST(ProcessRuntimeConfigTests, SteamBigPictureInputGuardIsStartedAndStoppedInsideProcessLifetime) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());

  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto execute_end = source.find("int proc_t::running()", execute_start);
  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  const auto terminate_end = source.find("bool proc_t::reload_configuration_from_file", terminate_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(execute_end, std::string::npos);
  ASSERT_NE(terminate_start, std::string::npos);
  ASSERT_NE(terminate_end, std::string::npos);

  const auto execute = source.substr(execute_start, execute_end - execute_start);
  const auto terminate = source.substr(terminate_start, terminate_end - terminate_start);
  const auto snapshot_guard = execute.find("snapshot_steam_big_picture_input_guard(");
  const auto nested_wsi_selected = execute.find("nested_wsi_session = true");
  const auto snapshot_guard_end = execute.find(");", snapshot_guard);
  const auto snapshot_guard_call = execute.substr(snapshot_guard, snapshot_guard_end - snapshot_guard);
  // Pinned to the prep loop rather than to that call's argument list: #450
  // reformatted the launch across lines and added a prep_output argument, which
  // broke the old literal without changing the ordering this test guards.
  const auto first_prep_launch = execute.find("for (; _app_prep_it != std::end(_app.prep_cmds); ++_app_prep_it)");
  const auto failed_launch_guard = execute.find("stop_guard_on_failed_launch = util::fail_guard");
  const auto failed_launch_stop = execute.find("stop_steam_big_picture_input_guard();", failed_launch_guard);
  const auto first_cage_launch = execute.find("start_cage_with_runtime_fallback(game_cmd)");
  const auto first_main_launch = execute.find("_process = platf::run_command(");
  const auto start_guard = execute.find("start_steam_big_picture_input_guard(");
  const auto launch_committed = execute.find("stop_guard_on_failed_launch.disable()");
  ASSERT_NE(snapshot_guard, std::string::npos);
  ASSERT_NE(nested_wsi_selected, std::string::npos);
  ASSERT_NE(snapshot_guard_end, std::string::npos);
  ASSERT_NE(first_prep_launch, std::string::npos);
  ASSERT_NE(failed_launch_guard, std::string::npos);
  ASSERT_NE(failed_launch_stop, std::string::npos);
  ASSERT_NE(first_cage_launch, std::string::npos);
  ASSERT_NE(first_main_launch, std::string::npos);
  ASSERT_NE(start_guard, std::string::npos);
  ASSERT_NE(launch_committed, std::string::npos);
  EXPECT_LT(nested_wsi_selected, snapshot_guard);
  EXPECT_NE(snapshot_guard_call.find("nested_wsi_session"), std::string::npos)
    << "nested WSI selection must disable the labwc Big Picture compatibility guard";
  EXPECT_LT(snapshot_guard, first_prep_launch);
  EXPECT_LT(snapshot_guard, start_guard);
  EXPECT_LT(failed_launch_guard, failed_launch_stop);
  EXPECT_LT(failed_launch_stop, start_guard);
  EXPECT_LT(start_guard, first_cage_launch);
  EXPECT_LT(start_guard, first_main_launch);
  EXPECT_LT(first_main_launch, launch_committed);
  const auto stop_guard = terminate.find("stop_steam_big_picture_input_guard()");
  const auto cleanup_generation = terminate.find("terminate_isolated_session_generation();");
  const auto retry_retained_shutdown = terminate.find(
    "retry_retained_steam_shutdown()",
    cleanup_generation
  );
  const auto forward_policy = terminate.find(
    "should_forward_steam_shutdown_undo_without_launch(",
    cleanup_generation
  );
  const auto retain_shutdown_claim = terminate.find(
    "_retained_steam_shutdown.emplace(",
    forward_policy
  );
  const auto generic_undo_dispatch = terminate.find(
    "auto child = platf::run_command(cmd.elevated, true, cmd.undo_cmd",
    forward_policy
  );
  const auto finish_generation = terminate.find("finish_isolated_session_generation_cleanup();");
  ASSERT_NE(stop_guard, std::string::npos);
  ASSERT_NE(cleanup_generation, std::string::npos);
  ASSERT_NE(retry_retained_shutdown, std::string::npos);
  ASSERT_NE(forward_policy, std::string::npos);
  ASSERT_NE(retain_shutdown_claim, std::string::npos);
  ASSERT_NE(generic_undo_dispatch, std::string::npos);
  ASSERT_NE(finish_generation, std::string::npos);
  EXPECT_LT(stop_guard, cleanup_generation);
  EXPECT_LT(cleanup_generation, retry_retained_shutdown);
  EXPECT_LT(retry_retained_shutdown, forward_policy);
  EXPECT_LT(cleanup_generation, forward_policy);
  EXPECT_LT(forward_policy, retain_shutdown_claim);
  EXPECT_LT(retain_shutdown_claim, generic_undo_dispatch);
  EXPECT_LT(generic_undo_dispatch, finish_generation);
  EXPECT_LT(cleanup_generation, finish_generation);

  const auto retained_launch_gate = execute.find("if (_retained_steam_shutdown)");
  const auto retained_generation_revalidation = execute.find(
    "isolated_session_generation_blocks_launch("
  );
  ASSERT_NE(retained_launch_gate, std::string::npos);
  ASSERT_NE(retained_generation_revalidation, std::string::npos);
  EXPECT_LT(retained_launch_gate, retained_generation_revalidation)
    << "a pending singleton claim must block launch before generation revalidation can clear other retained state";
}

TEST(ProcessRuntimeConfigTests, IsolatedSteamCleanupUsesNoLaunchForwarder) {
  proc::ctx_t app {};
  app.name = "Steam Big Picture";
  app.detached = {"setsid steam -gamepadui"};

  proc::cmd_t shutdown_undo {
    std::string {},
    std::string {"setsid -f steam -shutdown"},
    false
  };

  EXPECT_TRUE(proc::should_skip_steam_shutdown_undo_after_cage_cleanup_for_tests(
    shutdown_undo, true
  )) << "cage cleanup owns Steam shutdown even when exact capture failed closed";
  EXPECT_FALSE(proc::should_forward_steam_shutdown_undo_without_launch_for_tests(
    app, shutdown_undo, true
  ));
  EXPECT_TRUE(proc::should_forward_steam_shutdown_undo_without_launch_for_tests(
    app, shutdown_undo, false
  )) << "non-cage detached generation cleanup must use the no-bootstrap forwarder";

  proc::ctx_t unclassified_app {};
  unclassified_app.name = "Custom Cage App";
  unclassified_app.cmd = "/usr/bin/custom-launcher";
  EXPECT_TRUE(proc::should_skip_steam_shutdown_undo_after_cage_cleanup_for_tests(
    shutdown_undo, true
  )) << "immutable cage ownership plus an explicit Steam shutdown undo must fail closed";
  EXPECT_FALSE(proc::should_forward_steam_shutdown_undo_without_launch_for_tests(
    unclassified_app, shutdown_undo, false
  )) << "unrelated non-cage apps keep their explicitly configured undo";

  proc::cmd_t unrelated_undo {
    std::string {},
    std::string {"true"},
    false
  };
  EXPECT_FALSE(proc::should_forward_steam_shutdown_undo_without_launch_for_tests(
    app, unrelated_undo, false
  ));

  proc::cmd_t elevated_shutdown {
    std::string {},
    std::string {"setsid -f steam -shutdown"},
    true
  };
  EXPECT_FALSE(proc::should_forward_steam_shutdown_undo_without_launch_for_tests(
    app, elevated_shutdown, false
  )) << "explicit elevated commands are not replaced with a user-session forwarder";
}


TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorRecognizesSteamWebHelper) {
  EXPECT_TRUE(proc::desktop_steam_client_process_for_tests(
    "steamwebhelper",
    "/opt/steam-test/Steam/ubuntu12_64/steamwebhelper",
    std::string("/opt/steam-test/Steam/ubuntu12_64/steamwebhelper") + char(0) + "-type=zygote"
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorIgnoresTransientShutdownClient) {
  EXPECT_FALSE(proc::desktop_steam_client_process_for_tests(
    "steam",
    "/usr/bin/steam",
    std::string("steam") + char(0) + "-shutdown"
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorRecognizesPersistentSteamRT3LoggerClient) {
  // Model the persistent SteamOS Desktop autostart client holding steam.pipe.
  // Use a synthetic path with the recorded runtime flags and NUL boundaries.
  constexpr char client_argv[] =
    "/fixture/Steam/steamrt64/steam\0"
    "-srt-logger-opened\0-steamdeck\0-pipewire\0-silent\0";
  const std::string cmdline {client_argv, sizeof(client_argv) - 1};
  const std::string running_status = "Name:\tsteam\nState:\tS (sleeping)\n";
  const auto active = [&](std::string_view args, std::string_view status = {}, std::string_view environ = {}) {
    return proc::desktop_steam_client_process_for_tests(
      "steam", "/fixture/Steam/steamrt64/steam", args, status, environ
    );
  };
  EXPECT_TRUE(active(cmdline, running_status));
  EXPECT_FALSE(active(cmdline + "-shutdown" + char(0), running_status));
  EXPECT_FALSE(active(cmdline + "-child-update-ui" + char(0), running_status));
  EXPECT_FALSE(active(cmdline, "Name:\tsteam\nState:\tZ (zombie)\n"));
  EXPECT_FALSE(active(cmdline, running_status, std::string("POLARIS_PRIVATE_SESSION=1") + char(0)));
  EXPECT_TRUE(active(cmdline, running_status, std::string("POLARIS_PRIVATE_SESSION=0") + char(0)));
  EXPECT_FALSE(proc::desktop_steam_client_process_for_tests(
    "srt-logger", "/usr/bin/srt-logger", std::string("srt-logger") + char(0) + "-srt-logger-opened", running_status
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorIgnoresZombieShutdownRemnant) {
  EXPECT_FALSE(proc::desktop_steam_client_process_for_tests(
    "steam",
    "",
    "",
    "Name:\tsteam\nState:\tZ (zombie)\nPPid:\t275560\n"
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorDistinguishesPolarisPrivateSessionOwnership) {
  const auto process_source = read_source_file_for_contract("src/process.cpp");
  const auto launch_source = read_source_file_for_contract("src/platform/linux/session_launch_linux.cpp");
  const auto cage_source = read_source_file_for_contract("src/platform/linux/cage_display_router.cpp");
  ASSERT_FALSE(process_source.empty());
  ASSERT_FALSE(launch_source.empty());
  ASSERT_FALSE(cage_source.empty());

  const auto detector_start = process_source.find("bool desktop_steam_client_active_impl()");
  const auto detector_end = process_source.find(
    "desktop_launch_safety_policy_t resolve_desktop_launch_safety_policy_impl(",
    detector_start
  );
  ASSERT_NE(detector_start, std::string::npos);
  ASSERT_NE(detector_end, std::string::npos);
  const auto detector = process_source.substr(detector_start, detector_end - detector_start);

  EXPECT_NE(detector.find("read_proc_status_file_result(pid, \"environ\")"), std::string::npos);
  EXPECT_NE(detector.find("proc_environ_is_polaris_private_session"), std::string::npos);
  EXPECT_NE(
    launch_source.find("env[\"POLARIS_PRIVATE_SESSION\"] = \"1\""),
    std::string::npos
  );
  EXPECT_NE(
    cage_source.find("environment[\"POLARIS_PRIVATE_SESSION\"] = \"1\""),
    std::string::npos
  );
  EXPECT_NE(process_source.find("key == \"POLARIS_PRIVATE_SESSION\"sv"), std::string::npos);
  EXPECT_NE(process_source.find("_env.erase(\"POLARIS_PRIVATE_SESSION\")"), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, PrivateLaunchRefusalLogsTheAggregatePhysicalDisplayRisk) {
  const auto nvhttp_source = read_source_file_for_contract("src/nvhttp.cpp");
  const auto confighttp_source = read_source_file_for_contract("src/confighttp.cpp");
  ASSERT_FALSE(nvhttp_source.empty());
  ASSERT_FALSE(confighttp_source.empty());

  EXPECT_EQ(nvhttp_source.find(" desktop_game_active="), std::string::npos);
  EXPECT_EQ(confighttp_source.find(" desktop_game_active="), std::string::npos);
  EXPECT_NE(nvhttp_source.find(" physical_display_risk="), std::string::npos);
  EXPECT_NE(confighttp_source.find(" physical_display_risk="), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorIgnoresExactPolarisPrivateSessionMarker) {
  const std::string running_status = "Name:\tsteam\nState:\tS (sleeping)\n";
  const std::string private_session = std::string("POLARIS_PRIVATE_SESSION=1") + char(0);

  EXPECT_FALSE(proc::desktop_steam_client_process_for_tests(
    "steam",
    "/opt/steam/ubuntu12_32/steam",
    "/opt/steam/ubuntu12_32/steam",
    running_status,
    private_session
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorKeepsUnmarkedAndMalformedMarkersBlocked) {
  const std::string running_status = "Name:\tsteam\nState:\tS (sleeping)\n";
  const std::string false_marker = std::string("POLARIS_PRIVATE_SESSION=0") + char(0);
  const std::string unterminated_marker = "POLARIS_PRIVATE_SESSION=1";

  EXPECT_TRUE(proc::desktop_steam_client_process_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", running_status, ""
  ));
  EXPECT_TRUE(proc::desktop_steam_client_process_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", running_status, false_marker
  ));
  EXPECT_TRUE(proc::desktop_steam_client_process_for_tests(
    "steam", "/opt/steam/ubuntu12_32/steam", "/opt/steam/ubuntu12_32/steam", running_status, unterminated_marker
  ));
}

TEST(ProcessRuntimeConfigTests, DesktopSteamProcScannerIgnoresMarkedPrivateSessionProcess) {
#ifdef __linux__
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    setenv("POLARIS_PRIVATE_SESSION", "1", 1);
    execl("/bin/sleep", "steam", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  bool observed = false;
  for (int attempt = 0; attempt < 40; ++attempt) {
    std::ifstream cmdline("/proc/" + std::to_string(child) + "/cmdline", std::ios::binary);
    const std::string bytes {
      std::istreambuf_iterator<char> {cmdline}, std::istreambuf_iterator<char> {}
    };
    if (bytes.starts_with(std::string("steam") + char(0))) {
      observed = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(observed);
  EXPECT_FALSE(proc::desktop_steam_proc_scan_only_pid_for_tests(child));
#else
  GTEST_SKIP() << "Linux-only desktop Steam proc scanner";
#endif
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorFailsClosedOnProcOpenError) {
#ifdef __linux__
  EXPECT_TRUE(proc::desktop_steam_proc_open_error_fails_closed_for_tests());
#else
  GTEST_SKIP() << "Linux-only desktop Steam proc scanner";
#endif
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorFailsClosedOnProcEnumerationError) {
#ifdef __linux__
  EXPECT_TRUE(proc::desktop_steam_proc_enumeration_error_fails_closed_for_tests());
#else
  GTEST_SKIP() << "Linux-only desktop Steam proc scanner";
#endif
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorFailsClosedOnProcReadError) {
#ifdef __linux__
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    execl("/bin/sleep", "sleep", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};
  for (int attempt = 0; attempt < 40; ++attempt) {
    std::ifstream status("/proc/" + std::to_string(child) + "/status");
    if (status.good()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  EXPECT_TRUE(proc::desktop_steam_proc_read_error_fails_closed_for_tests(child));
#else
  GTEST_SKIP() << "Linux-only desktop Steam proc scanner";
#endif
}

TEST(ProcessRuntimeConfigTests, DesktopSteamDetectorFailsClosedOnProcEnvironReadError) {
#ifdef __linux__
  const auto child = fork();
  ASSERT_GE(child, 0);
  if (child == 0) {
    execl("/bin/sleep", "steam", "60", nullptr);
    _exit(127);
  }
  linux_child_guard_t child_guard {child};

  bool observed = false;
  for (int attempt = 0; attempt < 40; ++attempt) {
    std::ifstream cmdline("/proc/" + std::to_string(child) + "/cmdline", std::ios::binary);
    const std::string bytes {
      std::istreambuf_iterator<char> {cmdline}, std::istreambuf_iterator<char> {}
    };
    if (bytes.starts_with(std::string("steam") + char(0))) {
      observed = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  ASSERT_TRUE(observed);
  EXPECT_TRUE(proc::desktop_steam_proc_environ_read_error_fails_closed_for_tests(child));
#else
  GTEST_SKIP() << "Linux-only desktop Steam proc scanner";
#endif
}

TEST(ProcessRuntimeConfigTests, DesktopSteamActiveOffersExplicitForcePrivateShutdown) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    false,
    true,
    true,
    true,
    false
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canForceCloseDesktopSteamForPrivateStream);
  EXPECT_EQ(policy.recommendedAction, "refuse_private_stream");
}

TEST(ProcessRuntimeConfigTests, ExplicitForcePrivateAfterDesktopSteamShutdownAllowsPrivateLaunch) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    false,
    true,
    true,
    false,
    true
  );

  EXPECT_TRUE(policy.canLaunchPrivateStream);
  EXPECT_EQ(policy.recommendedAction, "force_private_stream_after_desktop_steam_shutdown");
}

TEST(ProcessRuntimeConfigTests, ForcePrivateFlagWithoutPrivateStreamDoesNotEscalatePolicy) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    false,
    false,
    true,
    true,
    false,
    true
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_EQ(policy.recommendedAction, "launch_desktop_stream");
}

TEST(ProcessRuntimeConfigTests, ExplicitMirrorBeatsContradictoryForcePrivateFlag) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    true,
    true,
    true,
    false,
    true
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_EQ(policy.recommendedAction, "mirror_desktop");
}

TEST(ProcessRuntimeConfigTests, DesktopSteamActiveRefusesUnsafePrivateSteamLaunch) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    false,
    true,
    true,
    false
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_TRUE(policy.physicalDisplayRisk);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "refuse_private_stream");

  const auto contract = proc::desktop_launch_safety_policy_to_json(policy);
  EXPECT_TRUE(contract.at("desktopSteamActive"));
  EXPECT_TRUE(contract.at("physicalDisplayRisk"));
  EXPECT_FALSE(contract.at("canLaunchPrivateStream"));
  EXPECT_TRUE(contract.at("canMirrorDesktop"));
  EXPECT_EQ(contract.at("recommendedAction"), "refuse_private_stream");
}

TEST(ProcessRuntimeConfigTests, ActiveDesktopGameRefusesUnsafePrivateLaunch) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    false,
    false,
    false,
    true
  );

  EXPECT_FALSE(policy.desktopSteamActive);
  EXPECT_TRUE(policy.physicalDisplayRisk);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "refuse_private_stream");
}

TEST(ProcessRuntimeConfigTests, ExplicitMirrorDesktopReportsPhysicalDisplayRisk) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    true,
    true,
    true,
    false
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_TRUE(policy.physicalDisplayRisk);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "mirror_desktop");
}

TEST(ProcessRuntimeConfigTests, NvHttpStreamingLaunchPolicyRefusesUnsafePrivateSteamLaunch) {
  nvhttp::args_t args;

  const auto policy = nvhttp::resolve_streaming_launch_safety_policy_for_tests(
    args,
    true,
    true,
    true,
    false
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_TRUE(policy.physicalDisplayRisk);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "refuse_private_stream");
}

TEST(ProcessRuntimeConfigTests, NvHttpStreamingLaunchPolicyAcceptsExplicitMirrorDesktopQueryParam) {
  nvhttp::args_t args;
  args.emplace("launchMode", "mirror_desktop");

  const auto policy = nvhttp::resolve_streaming_launch_safety_policy_for_tests(
    args,
    true,
    true,
    true,
    false
  );

  EXPECT_TRUE(policy.desktopSteamActive);
  EXPECT_TRUE(policy.physicalDisplayRisk);
  EXPECT_FALSE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "mirror_desktop");
}

TEST(ProcessRuntimeConfigTests, ClearPrivateSteamLaunchIsAllowed) {
  const auto policy = proc::resolve_desktop_launch_safety_policy_for_tests(
    true,
    false,
    true,
    false,
    false
  );

  EXPECT_FALSE(policy.desktopSteamActive);
  EXPECT_FALSE(policy.physicalDisplayRisk);
  EXPECT_TRUE(policy.canLaunchPrivateStream);
  EXPECT_TRUE(policy.canMirrorDesktop);
  EXPECT_EQ(policy.recommendedAction, "launch_private_stream");
}

TEST(ProcessRuntimeConfigTests, DesktopMirrorAppOverridesPairedVirtualDisplayPreference) {
  proc::ctx_t desktop;
  desktop.name = "Desktop";
  proc::set_launch_as(desktop, "desktop_display");

  rtsp_stream::launch_session_t launch_session;
  launch_session.virtual_display = true;
  launch_session.user_locked_virtual_display = true;
  launch_session.mirror_desktop = false;

  proc::apply_app_display_semantics(desktop, launch_session);

  EXPECT_TRUE(launch_session.mirror_desktop);
  EXPECT_FALSE(launch_session.virtual_display);
  EXPECT_TRUE(launch_session.user_locked_virtual_display)
    << "the semantic overrides this launch without mutating paired settings";
}

#ifdef __linux__
// polaris#626. A host in Steam Game Mode has one screen and one Steam, and that Steam is the
// session. Whatever a client asks for, the stream is that screen, and nothing closes that Steam.
namespace {
  /// Pins session_live() for one scope. An ASSERT that stops a test halfway still lets it go.
  struct game_mode_session_pin_t {
    explicit game_mode_session_pin_t(bool live) {
      platf::game_mode_host::set_session_live_for_tests(live);
    }

    game_mode_session_pin_t(const game_mode_session_pin_t &) = delete;
    game_mode_session_pin_t &operator=(const game_mode_session_pin_t &) = delete;

    ~game_mode_session_pin_t() {
      platf::game_mode_host::set_session_live_for_tests(std::nullopt);
    }
  };
}  // namespace

class AppLaunchAsProcessTests: public testing::Test {
protected:
  void SetUp() override {
    runtime_dir = test_paths::root() / "launch-as-runtime";
    std::filesystem::create_directories(runtime_dir);
    if (const char *path = std::getenv("PATH")) saved_path = path;
    setenv("PATH", runtime_dir.c_str(), 1);
    for (const auto binary : {"labwc", "wlr-randr", "gamescope"}) {
      const auto path = runtime_dir / binary;
      std::ofstream {path} << "#!/bin/sh\nexit 0\n";
      std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    }
    config::video.capture.clear();
    config::video.linux_display.stream_mode = "headless_stream";
    config::video.linux_display.headless_mode = true;
    config::video.linux_display.use_cage_compositor = true;
    config::video.linux_display.private_runtime = "labwc";
    stream_display_policy::forget_host_default();
    launch_failure::clear();
  }
  void TearDown() override {
    launch_failure::clear();
    stream_display_policy::forget_host_default();
    config::video.linux_display = saved_display;
    config::video.capture = saved_capture;
    if (saved_path) setenv("PATH", saved_path->c_str(), 1); else unsetenv("PATH");
    std::error_code ignored;
    std::filesystem::remove_all(runtime_dir, ignored);
  }
  game_mode_session_pin_t game_mode {false};
  decltype(config::video.linux_display) saved_display = config::video.linux_display;
  std::string saved_capture = config::video.capture;
  std::optional<std::string> saved_path;
  std::filesystem::path runtime_dir;
};

TEST_F(AppLaunchAsProcessTests, FixedPrivateModesBeatPairedAndUnlockedVirtualRequests) {
  for (const auto mode : {"headless_stream", "windowed_stream", "gamescope_stream"}) {
    for (const bool locked : {false, true}) {
      SCOPED_TRACE(std::string {mode} + (locked ? " paired" : " unlocked"));
      proc::ctx_t app;
      proc::set_launch_as(app, mode);
      const auto result = proc::resolve_launch_selection_for_app(app, {
        .requested_selection = "host_virtual_display", .launch_virtual_display = true,
        .virtual_display_user_locked = locked,
      });
      EXPECT_EQ(result.refusal, 0);
      EXPECT_TRUE(result.pinned);
      EXPECT_EQ(result.selection, mode);
    }
  }
}

TEST_F(AppLaunchAsProcessTests, FreshUnavailablePinWinsBeforeAClientConflictAndCanRecover) {
  proc::ctx_t app;
  proc::set_launch_as(app, "headless_stream");
  std::filesystem::remove(runtime_dir / "labwc");
  const proc::launch_selection_request_t request {.client_named_selection = "desktop_display"};
  EXPECT_EQ(proc::refuse_app_launch_as_before_launch(app, request), 503);
  auto failure = launch_failure::take();
  ASSERT_TRUE(failure);
  EXPECT_EQ(failure->code, "app_launch_mode_unavailable");
  EXPECT_NE(failure->message.find("labwc"), std::string::npos);
  EXPECT_NE(failure->action.find("Launch as"), std::string::npos);
  const auto binary = runtime_dir / "labwc";
  std::ofstream {binary} << "#!/bin/sh\nexit 0\n";
  std::filesystem::permissions(binary, std::filesystem::perms::owner_all);
  EXPECT_EQ(proc::refuse_app_launch_as_before_launch(app, request), 409);
  failure = launch_failure::take();
  ASSERT_TRUE(failure);
  EXPECT_EQ(failure->code, "app_launch_mode_pinned");
  EXPECT_NE(failure->message.find("Mirror Desktop"), std::string::npos);
  EXPECT_EQ(proc::refuse_app_launch_as_before_launch(app, {}), 0);
}

TEST_F(AppLaunchAsProcessTests, GameModeRefusesEveryFixedPinButWatchersKeepOwnerMode) {
  platf::game_mode_host::set_session_live_for_tests(true);
  for (const auto mode : {"headless_stream", "windowed_stream", "gamescope_stream", "host_virtual_display", "desktop_takeover"}) {
    SCOPED_TRACE(mode);
    proc::ctx_t app;
    proc::set_launch_as(app, mode);
    EXPECT_EQ(proc::refuse_app_launch_as_before_launch(app, {}), 503);
    const auto failure = launch_failure::take();
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, "app_launch_mode_unavailable");
    EXPECT_NE(failure->message.find("Steam Game Mode"), std::string::npos);
    const auto watcher = proc::resolve_launch_selection_for_app(app, {.client_named_selection = "desktop_display", .watch_only = true});
    EXPECT_EQ(watcher.refusal, 0);
    EXPECT_TRUE(watcher.pinned);
    EXPECT_EQ(watcher.selection, mode);
  }
  for (const auto mode : {"host_default", "desktop_display"}) {
    proc::ctx_t app;
    proc::set_launch_as(app, mode);
    const auto result = proc::resolve_launch_selection_for_app(app, {.requested_selection = "headless_stream"});
    EXPECT_EQ(result.refusal, 0);
    EXPECT_EQ(result.selection, "desktop_display");
  }
  proc::ctx_t unknown;
  proc::set_launch_as(unknown, "Host_Default");
  EXPECT_EQ(proc::refuse_app_launch_as_before_launch(unknown, {.watch_only = true}), 503);
  const auto failure = launch_failure::take();
  ASSERT_TRUE(failure);
  EXPECT_NE(failure->message.find("an unknown mode"), std::string::npos);
}

TEST_F(AppLaunchAsProcessTests, ResumePinRefusalCarriesItsCodeAndActionToTheXmlResponse) {
  proc::ctx_t app;
  app.uuid = "launch-as-resume-refusal";
  proc::set_launch_as(app, "headless_stream");
  proc::proc_t process {boost::process::v1::environment {}, {app}};
  auto owner = std::make_shared<rtsp_stream::launch_session_t>();
  owner->stream_mode = "headless_stream";
  owner->client_named_selection = "headless_stream";
  owner->client_selected_topology = true;
  process.set_active_launch_for_tests(app, owner);
  auto request = std::make_shared<rtsp_stream::launch_session_t>();
  request->client_named_selection = "desktop_display";
  const auto status = process.validate_resolved_profile_for_running_app(request);
  EXPECT_EQ(status, 409);
  boost::property_tree::ptree response;
  nvhttp::put_launch_refusal_for_tests(response, status, "generic resume failure");
  EXPECT_EQ(response.get<int>("root.<xmlattr>.status_code"), 409);
  EXPECT_EQ(response.get<std::string>("root.<xmlattr>.error_code"), "app_launch_mode_pinned");
  EXPECT_NE(response.get<std::string>("root.<xmlattr>.error_action").find("Launch as"), std::string::npos);
  EXPECT_NE(response.get<std::string>("root.<xmlattr>.status_message").find("Mirror Desktop"), std::string::npos);
  EXPECT_FALSE(launch_failure::pending);
}

TEST_F(AppLaunchAsProcessTests, AWatcherKeepsAPinnedOwnersSemanticsWhenGameModeStarts) {
  proc::ctx_t app;
  app.uuid = "launch-as-viewer-owner";
  proc::set_launch_as(app, "headless_stream");
  proc::proc_t process {boost::process::v1::environment {}, {app}};
  auto owner = std::make_shared<rtsp_stream::launch_session_t>();
  owner->stream_mode = owner->expected_stream_mode = "headless_stream";
  owner->client_named_selection = "headless_stream";
  owner->client_selected_topology = true;
  owner->requested_fps = owner->fps = 60000;
  process.set_active_launch_for_tests(app, owner);
  platf::game_mode_host::set_session_live_for_tests(true);
  auto viewer = std::make_shared<rtsp_stream::launch_session_t>();
  viewer->watch_only = true;
  viewer->requested_fps = viewer->fps = 60000;
  viewer->expected_stream_mode = "headless_stream";
  viewer->client_named_selection = "desktop_display";
  viewer->mirror_desktop = true;
  EXPECT_EQ(process.validate_resolved_profile_for_running_app(viewer), 0);
  EXPECT_EQ(viewer->client_named_selection, "headless_stream");
  EXPECT_TRUE(viewer->client_selected_topology);
  EXPECT_FALSE(viewer->mirror_desktop) << "the already-admitted owner generation is still private";
  EXPECT_FALSE(viewer->virtual_display);
}

TEST_F(AppLaunchAsProcessTests, CatalogueReloadPreservesTheRunningGenerationsPinAndReturnsAnOwnedCopy) {
  proc::ctx_t app;
  app.name = "Pinned game";
  app.uuid = "launch-as-running-generation";
  proc::set_launch_as(app, "headless_stream");
  proc::proc_t process {boost::process::v1::environment {}, {app}};
  EXPECT_FALSE(process.running_app_context());
  process.set_active_launch_for_tests(app, std::make_shared<rtsp_stream::launch_session_t>());
  auto edited = app;
  proc::set_launch_as(edited, "host_virtual_display");
  process.reload_configuration(proc::proc_t {boost::process::v1::environment {}, {edited}});
  const auto active = process.running_app_context();
  ASSERT_TRUE(active);
  EXPECT_EQ(active->launch_as, "headless_stream");
  ASSERT_EQ(process.get_apps().size(), 1u);
  EXPECT_EQ(process.get_apps().front().launch_as, "host_virtual_display");
  auto owned = *active;
  owned.launch_as = "desktop_takeover";
  EXPECT_EQ(process.running_app_context()->launch_as, "headless_stream");
}

TEST(ProcessRuntimeConfigTests, EveryLaunchOnAGameModeHostIsAStreamOfTheGameModeScreen) {
  proc::ctx_t game;
  game.name = "A Steam Game";
  game.desktop_mirror = false;

  // A launch session holds atomics and cannot be copied, so each case asks for the same thing afresh.
  const auto ask_for_private = [](rtsp_stream::launch_session_t &session) {
    session.mirror_desktop = false;
    session.virtual_display = true;
    session.stream_mode = "headless_stream";
  };

  rtsp_stream::launch_session_t on_the_desktop;
  {
    const game_mode_session_pin_t desktop {false};
    ask_for_private(on_the_desktop);
    proc::apply_app_display_semantics(game, on_the_desktop);
  }
  EXPECT_FALSE(on_the_desktop.mirror_desktop) << "the same host in Desktop Mode keeps the mode that was asked for";
  EXPECT_TRUE(on_the_desktop.virtual_display);

  rtsp_stream::launch_session_t in_game_mode;
  {
    const game_mode_session_pin_t game_mode {true};
    ask_for_private(in_game_mode);
    proc::apply_app_display_semantics(game, in_game_mode);
  }
  EXPECT_TRUE(in_game_mode.mirror_desktop);
  EXPECT_FALSE(in_game_mode.virtual_display);
  EXPECT_EQ(
    stream_display_policy::host_default_launch_selection({
      .requested_selection = in_game_mode.stream_mode,
      .mirror_desktop = in_game_mode.mirror_desktop,
      .launch_virtual_display = in_game_mode.virtual_display,
      .host_provides_private_display = true,
    }),
    "desktop_display"
  ) << "which is the mode the capture and input gates recognise";

  // Every launch reaches that rule, not only the ones through nvhttp: the console and the browser
  // stream start the app in execute_impl directly, before any client may have asked the host.
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto execute = source.substr(source.find("int proc_t::execute_impl("));
  const auto mirror_only = execute.find("if (app_desktop_mirror_applies(app, *launch_session)) {");
  const auto applied = execute.find("apply_app_display_semantics(app, *launch_session);");
  ASSERT_NE(mirror_only, std::string::npos);
  ASSERT_NE(applied, std::string::npos);
  const auto mirror_only_end = execute.find("\n    }\n", mirror_only);
  ASSERT_NE(mirror_only_end, std::string::npos);
  EXPECT_GT(applied, mirror_only_end) << "applied after that branch closes, for every app, not inside it";
}

TEST(ProcessRuntimeConfigTests, NothingClosesTheSteamThatIsRunningGameMode) {
  bool closed = true;
  {
    const game_mode_session_pin_t game_mode {true};
    closed = proc::request_desktop_steam_shutdown_for_private_stream();
  }
  EXPECT_FALSE(closed);

  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto shutdown_start = source.find("bool request_desktop_steam_shutdown_for_private_stream()");
  ASSERT_NE(shutdown_start, std::string::npos);
  const auto shutdown_end = source.find("bool ensure_steam_client_quiescent_for_doctor()", shutdown_start);
  ASSERT_NE(shutdown_end, std::string::npos);
  const auto shutdown = source.substr(shutdown_start, shutdown_end - shutdown_start);
  const auto refusal = shutdown.find("if (platf::game_mode_host::session_live()) {");
  const auto command = shutdown.find("run_steam_remote_shutdown_without_launch(");
  ASSERT_NE(refusal, std::string::npos);
  ASSERT_NE(command, std::string::npos);
  EXPECT_LT(refusal, command) << "the Game Mode refusal comes before any shutdown dispatch, for every caller";
  EXPECT_EQ(shutdown.find("canonical_steam_shutdown_command"), std::string::npos);
  EXPECT_EQ(shutdown.find("platf::run_command"), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, ALaunchOnAGameModeHostIsNeverAskedToCloseSteam) {
  proc::ctx_t steam_title;
  steam_title.name = "ANIMAL WELL";
  steam_title.source = "steam";
  steam_title.steam_appid = "813230";
  steam_title.detached = {"setsid steam steam://rungameid/813230"};

  // The same launch on a desktop host, with Steam open and a Private Stream configured, is the
  // case the prompt exists for. Pinned, so the test says the same on a machine that is in Game Mode.
  proc::desktop_launch_safety_policy_t desktop;
  {
    const game_mode_session_pin_t on_the_desktop {false};
    desktop = proc::resolve_desktop_launch_safety_policy(true, false, false, steam_title, true, false);
  }
  EXPECT_TRUE(desktop.desktopSteamActive);
  EXPECT_TRUE(desktop.canForceCloseDesktopSteamForPrivateStream);
  EXPECT_EQ(desktop.recommendedAction, "refuse_private_stream");

  proc::desktop_launch_safety_policy_t game_mode;
  proc::desktop_launch_safety_policy_t after_shutdown;
  {
    const game_mode_session_pin_t in_game_mode {true};
    game_mode = proc::resolve_desktop_launch_safety_policy(true, false, true, steam_title, true, false);
    after_shutdown = proc::resolve_desktop_launch_safety_policy_after_shutdown(steam_title, false);
  }

  for (const auto &policy : {game_mode, after_shutdown}) {
    EXPECT_FALSE(policy.desktopSteamActive) << "the Steam that is running is the session, not a desktop Steam";
    EXPECT_FALSE(policy.physicalDisplayRisk) << "a client shows its prompt when either of these is set";
    EXPECT_FALSE(policy.canForceCloseDesktopSteamForPrivateStream);
    EXPECT_FALSE(policy.canLaunchPrivateStream);
    EXPECT_TRUE(policy.canMirrorDesktop);
    EXPECT_EQ(policy.recommendedAction, "mirror_desktop");
    EXPECT_NE(policy.privateStreamUnavailableReason.find("Game Mode"), std::string::npos);
    EXPECT_TRUE(policy.forcePrivateStreamLabel.empty()) << "there is nothing to force-close, so nothing to label";
  }
}

TEST(ProcessRuntimeConfigTests, AClientReadingAGameModeHostsModesIsToldTheMirrorItWillRun) {
  // Found on a Steam Deck: after Polaris restarted, Nova's library refresh read the client settings
  // and the game list before anything asked for serverinfo. Both still named the configured Private
  // Stream, which a Deck cannot run, so Nova planned Gamescope Stream, locked it, and refused the
  // mirror the host answered with. The Desktop tile could not open until something else had asked.
  const auto nvhttp = read_source_file_for_contract("src/nvhttp.cpp");
  for (const std::string handler : {"polarisClientSettings", "polarisGames", "polarisStreamPolicy"}) {
    const auto start = nvhttp.find("auto " + handler + " = [](resp_https_t response, req_https_t request) {");
    ASSERT_NE(start, std::string::npos) << handler;
    const auto next = nvhttp.find("\n    auto polaris", start + 1);
    const auto body = nvhttp.substr(start, next == std::string::npos ? std::string::npos : next - start);
    const auto authorised = body.find("get_verified_cert(request)");
    const auto reconciled = body.find("reconcile_game_mode_host();");
    ASSERT_NE(authorised, std::string::npos) << handler;
    ASSERT_NE(reconciled, std::string::npos) << handler << " describes the host's modes, so it has to hold the Game Mode mirror first";
    EXPECT_LT(authorised, reconciled) << handler << " asks nothing of an unpaired client";
    const auto described = body.find("build_client_settings_json(");
    if (described != std::string::npos) {
      EXPECT_LT(reconciled, described) << handler << " holds the mirror before it describes the modes";
    }
  }
}

TEST(ProcessRuntimeConfigTests, TheProfileAGameModeHostResolvesIsTheOneItsLaunchAccepts) {
  // A launch refuses an exact profile whose topology is not the one it ends up with. On a Steam Deck
  // the first request after a host start was the profile request, it resolved against the
  // configured Private Stream, and the launch, which is always a mirror in Game Mode, answered 409.
  const auto nvhttp = read_source_file_for_contract("src/nvhttp.cpp");
  const auto optimize = nvhttp.substr(nvhttp.find("auto polarisOptimize = [](resp_https_t response, req_https_t request) {"));
  const auto authorised = optimize.find("get_verified_cert(request)");
  const auto reconciled = optimize.find("reconcile_game_mode_host();");
  const auto resolved = optimize.find("proc::resolve_launch_selection_for_app(");
  ASSERT_NE(authorised, std::string::npos);
  ASSERT_NE(reconciled, std::string::npos);
  ASSERT_NE(resolved, std::string::npos);
  EXPECT_LT(authorised, reconciled);
  EXPECT_LT(reconciled, resolved) << "the held mode is in place before anything is resolved against it";

  const auto live = optimize.find("const bool game_mode_screen = platf::game_mode_host::session_live();");
  const auto mirror = optimize.find("const bool mirror_desktop = game_mode_screen || mirror_desktop_requested ||");
  ASSERT_NE(live, std::string::npos);
  ASSERT_NE(mirror, std::string::npos);
  EXPECT_LT(mirror, resolved) << "a client that asks for another mode is still told the one the launch will use";

  // Clients check the source against a fixed list, so the reason is new and the source is not.
  const auto game_mode_branch = optimize.find("if (game_mode_screen) {");
  ASSERT_NE(game_mode_branch, std::string::npos);
  const auto branch_source = optimize.find("topology_source = \"host_capability\";", game_mode_branch);
  const auto branch_reason = optimize.find("topology_reason_code = \"steam_game_mode_session\";", game_mode_branch);
  const auto next_branch = optimize.find("} else if (mirror_desktop) {", game_mode_branch);
  ASSERT_NE(next_branch, std::string::npos);
  EXPECT_LT(branch_source, next_branch);
  EXPECT_LT(branch_reason, next_branch);

  // And that is the topology the launch ends up with.
  EXPECT_EQ(
    stream_display_policy::host_default_launch_selection({.requested_selection = "gamescope_stream", .mirror_desktop = true, .host_provides_private_display = true}),
    "desktop_display"
  );
  EXPECT_EQ(
    stream_display_policy::host_default_launch_selection({.mirror_desktop = true, .host_provides_private_display = true}),
    "desktop_display"
  );
}

TEST(ProcessRuntimeConfigTests, EndSessionInGameModeClosesOnlyTheTitleThisStreamOpened) {
  // Remembered at launch: a Steam title, on a host in Game Mode, that was not open yet.
  EXPECT_EQ(proc::game_mode_title_to_remember_for_tests("813230", true, false), "813230");
  EXPECT_EQ(proc::game_mode_title_to_remember_for_tests("813230", true, true), "")
    << "a title someone was already playing on the device is theirs, and a stream that joins it leaves it open";
  EXPECT_EQ(proc::game_mode_title_to_remember_for_tests("813230", false, false), "")
    << "on a desktop host the Steam cleanup is what closes the title";
  EXPECT_EQ(proc::game_mode_title_to_remember_for_tests("", true, false), "") << "Desktop and other entries open no title";

  // Acted on only when someone ends the session on purpose.
  EXPECT_TRUE(proc::should_close_game_mode_title_for_tests("813230", true, true));
#ifdef __linux__
  // A Private Stream paused, then the host went into Game Mode: the resume says why it cannot come back.
  EXPECT_TRUE(proc::game_mode_replaced_paused_topology_for_tests(true, "desktop_display", "headless_stream"));
  EXPECT_FALSE(proc::game_mode_replaced_paused_topology_for_tests(true, "desktop_display", "desktop_display"))
    << "a stream that paused on the Game Mode screen comes back to it";
  EXPECT_FALSE(proc::game_mode_replaced_paused_topology_for_tests(false, "desktop_display", "headless_stream"))
    << "outside Game Mode a changed topology is the ordinary mismatch";
  EXPECT_FALSE(proc::game_mode_replaced_paused_topology_for_tests(true, "headless_stream", "windowed_stream"));
#endif
  EXPECT_FALSE(proc::should_close_game_mode_title_for_tests("813230", true, false))
    << "a paused session timing out, a client dropping, an unpair or a restart leaves the game where it was";
  EXPECT_FALSE(proc::should_close_game_mode_title_for_tests("", true, true));
  EXPECT_FALSE(proc::should_close_game_mode_title_for_tests("813230", false, true))
    << "the host left Game Mode in between, so the title went with the session";

  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  ASSERT_NE(terminate_start, std::string::npos);
  const auto terminate_end = source.find("\n  bool proc_t::reload_configuration_from_file(", terminate_start);
  ASSERT_NE(terminate_end, std::string::npos);
  const auto terminate = source.substr(terminate_start, terminate_end - terminate_start);
  const auto close_guard = terminate.find("if (should_close_game_mode_title(_game_mode_launched_appid, game_mode_live, session_ended_on_request)) {");
  const auto close_call = terminate.find("platf::steam_title::ask_to_close(_game_mode_launched_appid)");
  const auto forgotten = terminate.find("_game_mode_launched_appid.clear();");
  ASSERT_NE(close_guard, std::string::npos);
  ASSERT_NE(close_call, std::string::npos);
  ASSERT_NE(forgotten, std::string::npos);
  EXPECT_LT(close_guard, close_call);
  EXPECT_LT(close_call, forgotten) << "asked once, then forgotten, so a later stop cannot ask a title that a new launch did not open";

  // Desktop Steam has its own title owner and close helper. Count the Game Mode
  // target across the file, and all direct close calls inside this teardown.
  std::size_t callers = 0;
  for (auto at = source.find("steam_title::ask_to_close(_game_mode_launched_appid)"); at != std::string::npos;
       at = source.find("steam_title::ask_to_close(_game_mode_launched_appid)", at + 1)) {
    ++callers;
  }
  EXPECT_EQ(callers, 1u) << "the Game Mode title has exactly one close caller";
  const auto first_close = terminate.find("platf::steam_title::ask_to_close(");
  ASSERT_NE(first_close, std::string::npos);
  EXPECT_EQ(first_close, close_call);
  EXPECT_EQ(terminate.find("platf::steam_title::ask_to_close(", first_close + 1), std::string::npos)
    << "only the guarded Game Mode title close is called directly by End Session";

  // What counts as ending on purpose: a stop through request_session_shutdown (End Session from a
  // client, the Polaris session stop, the console's Disconnect), the terminate app, and end_session
  // (the console's Close App). Each marks only the stop it runs, and the paused-session timeout
  // and a drop of the last client go through terminate_if and terminate, which mark nothing.
  const auto raise = source.substr(source.find("int proc_t::execute_and_raise("));
  const auto rolled_back = raise.find("const session_end_request_scope_t ending {session_lifecycle_sync().stop_ends_session};");
  const auto rollback_teardown = raise.find("terminate_impl(false, true);");
  ASSERT_NE(rolled_back, std::string::npos)
    << "a launch whose publish fails ends what it opened, or a Game Mode title stays open with no stream";
  ASSERT_NE(rollback_teardown, std::string::npos);
  EXPECT_LT(rolled_back, rollback_teardown);

  const auto shutdown = source.substr(source.find("session_stop_result_t proc_t::request_session_shutdown("));
  const auto marked = shutdown.find("const session_end_request_scope_t ending {sync.stop_ends_session};");
  const auto stopped = shutdown.find("terminate_impl(false, true);");
  ASSERT_NE(marked, std::string::npos);
  ASSERT_NE(stopped, std::string::npos);
  EXPECT_LT(marked, stopped);
  // end_session() marks its stop only once that stop owns the gate: a request that loses the race
  // to another stop must neither mark it nor clear the mark that stop set.
  const auto stop_start = source.find("void proc_t::stop(");
  ASSERT_NE(stop_start, std::string::npos);
  const auto stop_end = source.find("\n  bool proc_t::terminate_if(", stop_start);
  ASSERT_NE(stop_end, std::string::npos);
  const auto stop_body = source.substr(stop_start, stop_end - stop_start);
  const auto gate = stop_body.find("_session_lifecycle_gate->begin_stop(");
  const auto lost = stop_body.find("return;", gate);
  const auto mark = stop_body.find("ending.emplace(session_lifecycle_sync().stop_ends_session);");
  const auto teardown = stop_body.find("terminate_impl(immediate, needs_refresh, prepared_matches);");
  ASSERT_NE(gate, std::string::npos);
  ASSERT_NE(lost, std::string::npos);
  ASSERT_NE(mark, std::string::npos);
  ASSERT_NE(teardown, std::string::npos);
  EXPECT_LT(lost, mark);
  EXPECT_LT(mark, teardown);
  EXPECT_NE(source.find("void proc_t::end_session(bool immediate, bool needs_refresh) {\n    stop(immediate, needs_refresh, true);"), std::string::npos);
  EXPECT_NE(source.find("void proc_t::terminate(bool immediate, bool needs_refresh) {\n    stop(immediate, needs_refresh, false);"), std::string::npos);
  const auto timeout = source.substr(source.find("bool proc_t::terminate_if("), 600);
  EXPECT_EQ(timeout.find("stop_ends_session"), std::string::npos) << "the resume timeout is not someone ending the session";
  const auto confighttp = read_source_file_for_contract("src/confighttp.cpp");
  const auto close_app = confighttp.substr(confighttp.find("void closeApp(resp_https_t response, req_https_t request)"), 700);
  EXPECT_NE(close_app.find("proc::proc.end_session_and_retire_owned_media();"), std::string::npos);
  const auto owned_end_start = source.find("void proc_t::end_session_and_retire_owned_media()");
  ASSERT_NE(owned_end_start, std::string::npos);
  const auto owned_end_stop = source.find("void proc_t::stop(", owned_end_start);
  ASSERT_NE(owned_end_stop, std::string::npos);
  const auto owned_console_end = source.substr(owned_end_start, owned_end_stop - owned_end_start);
  EXPECT_NE(owned_console_end.find("stop(false, true, true, true);"), std::string::npos)
    << "Console Close still marks its admitted stop as an intentional End";
  // The console's Disconnect force-stops when the owner's shutdown does not stop, and Browser
  // Stream's Stop ends the app it owns: both are someone ending the session on purpose.
  EXPECT_NE(confighttp.find("WebUI disconnect: force-stop after outcome="), std::string::npos);
  const auto force_stop = confighttp.substr(confighttp.find("WebUI disconnect: force-stop after outcome="), 400);
  EXPECT_NE(force_stop.find("proc::proc.end_session();"), std::string::npos);
  const auto browser_stop = confighttp.substr(confighttp.find("BrowserStreamStop: async terminate owned app"), 200);
  EXPECT_NE(browser_stop.find("proc::proc.end_session(false, false);"), std::string::npos);

  // And both reach proc::execute without nvhttp, so they bring the Game Mode hold in line first.
  // Judged inside each launch function's own body: an opted-in #204 launch reconciles once more
  // earlier in the same function, so the reconcile that matters is the last one before the launch
  // session is built, and it must be the statement right before it, ahead of the execute call.
  const auto reconciled_before_launch = [](const std::string &file, const std::string &begin, const std::string &end,
                                           const std::string &constructor, const std::string &execute) {
    const auto start = file.find(begin);
    ASSERT_NE(start, std::string::npos) << begin;
    const auto stop = file.find(end, start);
    ASSERT_NE(stop, std::string::npos) << end;
    const auto body = file.substr(start, stop - start);
    const auto built = body.find(constructor);
    ASSERT_NE(built, std::string::npos) << constructor;
    const auto reconciled = body.rfind("nvhttp::reconcile_game_mode_host();", built);
    ASSERT_NE(reconciled, std::string::npos) << "no reconcile before " << constructor;
    const auto statement_end = reconciled + std::string_view {"nvhttp::reconcile_game_mode_host();"}.size();
    EXPECT_EQ(body.substr(statement_end, built - statement_end).find(';'), std::string::npos)
      << "the reconcile is not the statement right before " << constructor;
    const auto executed = body.find(execute, built);
    ASSERT_NE(executed, std::string::npos) << execute;
    EXPECT_LT(reconciled, built);
    EXPECT_LT(built, executed);
  };
  reconciled_before_launch(
    confighttp,
    "void launchApp(resp_https_t response, req_https_t request) {",
    "void disconnect(resp_https_t response, req_https_t request) {",
    "auto launch_session = nvhttp::make_launch_session(true, false, launch_args, &named_cert);",
    "proc::proc.execute"
  );
  const auto browser = read_source_file_for_contract("src/browser_stream.cpp");
  // Browser Stream's create_session reaches the app through launch_isolated_app.
  const auto create_session_begin = browser.find("nlohmann::json create_session(");
  ASSERT_NE(create_session_begin, std::string::npos);
  EXPECT_NE(browser.find("launch_isolated_app(*app, launch_error)", create_session_begin), std::string::npos);
  reconciled_before_launch(
    browser,
    "bool launch_isolated_app(const proc::ctx_t &app, std::string &error_out) {",
    "bool helper_running_locked() {",
    "auto launch_session = browser_launch_session();",
    "proc::proc.execute"
  );
}

TEST(ProcessRuntimeConfigTests, ASteamTitleIsOneDirectLaunchInGameMode) {
  // The Big Picture launch mode opens Big Picture, then launches the title and launches it again
  // four seconds later. Game Mode is Big Picture already, and its Steam draws "Game already running"
  // over the game for the second launch.
  const std::vector<std::string> big_picture {
    "setsid steam -gamepadui",
    "setsid bash -lc \"sleep 6; steam steam://rungameid/813230 >/dev/null 2>&1 || true; sleep 4; exec steam -applaunch 813230 >/dev/null 2>&1 || true\"",
    "setsid obs --startreplaybuffer",
  };
  const auto launched = proc::game_mode_detached_commands_for_tests(big_picture, "813230", false);
  ASSERT_EQ(launched.size(), 2u);
  EXPECT_NE(launched[0].find("steam steam://rungameid/813230"), std::string::npos);
  EXPECT_EQ(launched[0].find("-applaunch"), std::string::npos);
  EXPECT_EQ(launched[1], "setsid obs --startreplaybuffer") << "what else the app runs beside Steam still runs";

  const auto joined = proc::game_mode_detached_commands_for_tests(big_picture, "813230", true);
  EXPECT_EQ(joined, (std::vector<std::string> {"setsid obs --startreplaybuffer"}))
    << "a title that is open already is joined, and nothing is sent to Steam";

  const std::vector<std::string> direct {"setsid steam steam://rungameid/813230"};
  EXPECT_EQ(proc::game_mode_detached_commands_for_tests(direct, "813230", false), direct);
}

TEST(ProcessRuntimeConfigTests, EndingAStreamNeverStopsTheSteamThatIsRunningGameMode) {
  // Every Steam title and the Big Picture entry carry an undo that stops Steam, added as cleanup
  // when the app has none of its own. Under Game Mode that Steam is the session.
  const proc::cmd_t shutdown {"", "setsid -f steam -shutdown", false};
  const proc::cmd_t close_big_picture {"", "setsid steam steam://close/bigpicture", false};
  const proc::cmd_t unrelated {"", "xrandr --output HDMI-1 --auto", false};

  EXPECT_TRUE(proc::should_skip_steam_stop_undo_in_game_mode_for_tests(shutdown, true));
  EXPECT_TRUE(proc::should_skip_steam_stop_undo_in_game_mode_for_tests(close_big_picture, true));
  EXPECT_FALSE(proc::should_skip_steam_stop_undo_in_game_mode_for_tests(unrelated, true))
    << "an undo that has nothing to do with Steam still runs";

  EXPECT_FALSE(proc::should_skip_steam_stop_undo_in_game_mode_for_tests(shutdown, false))
    << "on a desktop host the cleanup is what closes the Steam a stream opened";
  EXPECT_FALSE(proc::should_skip_steam_stop_undo_in_game_mode_for_tests(close_big_picture, false));

  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto undo_loop = source.substr(source.find("for (; _app_prep_it != _app_prep_begin; --_app_prep_it) {"));
  const auto guard = undo_loop.find("should_skip_steam_stop_undo_in_game_mode(cmd, steam_is_not_this_streams)");
  const auto forwarded = undo_loop.find("should_forward_steam_shutdown_undo_without_launch(");
  const auto executed = undo_loop.find("Executing Undo Cmd");
  ASSERT_NE(guard, std::string::npos);
  ASSERT_NE(forwarded, std::string::npos);
  ASSERT_NE(executed, std::string::npos);
  EXPECT_LT(guard, forwarded) << "before the route that forwards a shutdown to the running Steam";
  EXPECT_LT(guard, executed) << "and before the route that runs the undo as written";

  // A stream that started in Game Mode opened no Steam of its own, so its cleanup does not stop the
  // desktop Steam if the host has gone back to the desktop by the time the stream ends.
  const auto terminate_start = source.find("void proc_t::terminate_impl(");
  ASSERT_NE(terminate_start, std::string::npos);
  const auto terminate = source.substr(terminate_start);
  EXPECT_NE(terminate.find("const bool steam_is_not_this_streams = game_mode_live || _session_started_in_game_mode;"), std::string::npos);

  const auto retry = source.substr(source.find("bool proc_t::retry_retained_steam_shutdown() {"));
  const auto dropped = retry.find("if (platf::game_mode_host::session_live()) {");
  const auto resolved = retry.find("resolve_retained_steam_shutdown_claim(");
  ASSERT_NE(dropped, std::string::npos);
  ASSERT_NE(resolved, std::string::npos);
  EXPECT_LT(dropped, resolved) << "a shutdown kept from Desktop Mode is dropped, not retried against the session";
}
#endif

class ProcessResumeDisplayTests: public testing::Test {
protected:
  void SetUp() override {
    config::video.linux_display.stream_mode = "headless_stream";
    desktop.name = "Desktop";
    desktop.uuid = "resume-display-test";
    proc::set_launch_as(desktop, "desktop_display");
  }

  void TearDown() override {
    config::video.linux_display = saved_display;
  }

  std::shared_ptr<rtsp_stream::launch_session_t> request() {
    auto session = std::make_shared<rtsp_stream::launch_session_t>();
    session->resolved_profile_from_client = true;
    session->expected_stream_mode = "desktop_display";
    session->requested_fps = session->fps = 60000;
    return session;
  }

  void activate(const std::shared_ptr<rtsp_stream::launch_session_t> &session) {
    // Match execute_impl's normalization of a successfully launched app.
    proc::apply_app_display_semantics(desktop, *session);
    process.set_active_launch_for_tests(desktop, session);
  }

  decltype(config::video.linux_display) saved_display = config::video.linux_display;
  proc::ctx_t desktop {};
  proc::proc_t process {boost::process::v1::environment {}, {}};
};

TEST_F(ProcessResumeDisplayTests, DesktopResumeAppliesAppSemanticsToFreshRequest) {
  activate(request());
  for (const bool paired_virtual : {false, true}) {
    for (const std::string mode : {"", "headless_stream"}) {
      SCOPED_TRACE(mode + (paired_virtual ? " paired virtual" : " default"));
      auto resume = request();
      resume->stream_mode = mode;
      resume->virtual_display = paired_virtual;
      resume->user_locked_virtual_display = paired_virtual;
      ASSERT_FALSE(resume->mirror_desktop);

      EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 0);
      EXPECT_TRUE(resume->mirror_desktop);
      EXPECT_FALSE(resume->virtual_display);
      EXPECT_EQ(resume->user_locked_virtual_display, paired_virtual);
      EXPECT_EQ(resume->stream_mode, mode);
    }
  }
}

TEST_F(ProcessResumeDisplayTests, DesktopResumeRejectsWrongExpectedTopology) {
  activate(request());
  auto resume = request();
  resume->expected_stream_mode = "headless_stream";
  EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 409);
}

TEST_F(ProcessResumeDisplayTests, TakeoverResumePreservesExplicitAndConfiguredSelection) {
  for (const bool explicit_selection : {false, true}) {
    SCOPED_TRACE(explicit_selection);
    config::video.linux_display.stream_mode =
      explicit_selection ? "headless_stream" : "desktop_takeover";
    auto active = request();
    active->stream_mode = explicit_selection ? "desktop_takeover" : "";
    active->expected_stream_mode = "desktop_takeover";
    activate(active);
    // execute_impl creates a virtual output after resolving takeover mode.
    active->virtual_display = true;
    ASSERT_FALSE(active->mirror_desktop);

    auto resume = request();
    resume->stream_mode = active->stream_mode;
    resume->expected_stream_mode = "desktop_takeover";
    resume->virtual_display = explicit_selection;
    EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 0);
    EXPECT_FALSE(resume->mirror_desktop);
    EXPECT_EQ(resume->virtual_display, explicit_selection);
    EXPECT_TRUE(active->virtual_display);

    resume->mirror_desktop = true;
    EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 409);
  }
}

TEST_F(ProcessResumeDisplayTests, DesktopResumeRejectsChangeToTakeover) {
  activate(request());
  auto resume = request();
  resume->stream_mode = "desktop_takeover";
  resume->expected_stream_mode = "desktop_takeover";
  EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 409);
  EXPECT_FALSE(resume->mirror_desktop);
}

TEST_F(ProcessResumeDisplayTests, DesktopResumeRejectsForcePrivateChangesInBothDirections) {
  for (const bool active_force_private : {false, true}) {
    SCOPED_TRACE(active_force_private);
    auto active = request();
    active->force_private_after_desktop_steam_shutdown = active_force_private;
    activate(active);
    auto resume = request();
    resume->force_private_after_desktop_steam_shutdown = !active_force_private;
    EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 409);
    EXPECT_EQ(resume->force_private_after_desktop_steam_shutdown, !active_force_private);
  }
}

TEST_F(ProcessResumeDisplayTests, NonDesktopResumeStillRequiresMatchingMirrorFlag) {
  proc::set_launch_as(desktop, "host_default");
  auto active = request();
  active->mirror_desktop = true;
  activate(active);
  auto resume = request();
  resume->stream_mode = "desktop_display";
  EXPECT_EQ(process.validate_resolved_profile_for_running_app(resume), 409);
  EXPECT_FALSE(resume->mirror_desktop);
}

TEST_F(ProcessResumeDisplayTests, ViewerInheritsTheOwnersNamedVirtualDisplay) {
  auto active = request();
  active->stream_mode = "host_virtual_display";
  active->expected_stream_mode = "host_virtual_display";
  active->client_named_selection = "host_virtual_display";
  active->client_selected_topology = true;
  active->virtual_display = true;
  activate(active);
  ASSERT_FALSE(active->mirror_desktop);
  auto viewer = request();
  viewer->watch_only = true;
  viewer->stream_mode = "desktop_display";
  viewer->expected_stream_mode = "host_virtual_display";
  viewer->client_named_selection = "desktop_display";
  viewer->client_selected_topology = false;
  viewer->mirror_desktop = true;
  EXPECT_EQ(process.validate_resolved_profile_for_running_app(viewer), 0);
  EXPECT_EQ(viewer->client_named_selection, "host_virtual_display");
  EXPECT_TRUE(viewer->client_selected_topology);
  EXPECT_FALSE(viewer->mirror_desktop);
  EXPECT_TRUE(viewer->virtual_display);
}

TEST_F(ProcessResumeDisplayTests, ViewerKeepsActiveTakeoverSemantics) {
  auto active = request();
  active->stream_mode = "desktop_takeover";
  active->expected_stream_mode = "desktop_takeover";
  activate(active);
  active->virtual_display = true;
  auto viewer = request();
  viewer->watch_only = true;
  viewer->mirror_desktop = true;
  viewer->virtual_display = true;
  viewer->force_private_after_desktop_steam_shutdown = true;
  viewer->expected_stream_mode = "desktop_takeover";

  EXPECT_EQ(process.validate_resolved_profile_for_running_app(viewer), 0);
  EXPECT_EQ(viewer->stream_mode, "desktop_takeover");
  EXPECT_FALSE(viewer->mirror_desktop);
  EXPECT_TRUE(viewer->virtual_display);
  EXPECT_FALSE(viewer->force_private_after_desktop_steam_shutdown);
}
#endif

TEST(ProcessMigrationTests, ParseRepairsMalformedLegacyAppsJson) {
  const auto file_path = test_paths::root() / "legacy_apps_migration.json";

  const nlohmann::json legacy_apps = {
    {"version", 1},
    {"apps", {
      {
        {"name", "Legacy App"},
        {"uuid", 12345},
        {"allow-client-commands", "yes"},
        {"exclude-global-state-cmd", nlohmann::json::array({"off"})},
        {"auto-detach", nlohmann::json::array({"ON"})},
        {"wait-all", "YES"},
        {"terminate-on-pause", "true"},
        {"virtual-display", nlohmann::json::array({"on"})},
        {"last-launched", "1710000000"},
        {"exit-timeout", "bad"},
        {"scale-factor", "125"},
        {"prep-cmd", {{
          {"do", "echo hello"},
          {"elevated", nlohmann::json::array({"TRUE"})}
        }}},
        {"detached", {"echo ready"}}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), legacy_apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  ASSERT_TRUE(migrated_tree.contains("version"));
  EXPECT_EQ(migrated_tree["version"], 15);
  ASSERT_TRUE(migrated_tree.contains("apps"));
  ASSERT_TRUE(migrated_tree["apps"].is_array());
  ASSERT_EQ(migrated_tree["apps"].size(), 1);

  const auto &migrated_app = migrated_tree["apps"][0];
  EXPECT_TRUE(migrated_app["uuid"].is_string());
  EXPECT_TRUE(migrated_app["allow-client-commands"].is_boolean());
  EXPECT_TRUE(migrated_app["exclude-global-state-cmd"].is_boolean());
  EXPECT_TRUE(migrated_app["auto-detach"].is_boolean());
  EXPECT_TRUE(migrated_app["wait-all"].is_boolean());
  EXPECT_TRUE(migrated_app["terminate-on-pause"].is_boolean());
  EXPECT_TRUE(migrated_app["virtual-display"].is_boolean());
  EXPECT_TRUE(migrated_app["last-launched"].is_number_integer());
  EXPECT_TRUE(migrated_app["exit-timeout"].is_number_integer());
  EXPECT_TRUE(migrated_app["scale-factor"].is_number_integer());
  EXPECT_TRUE(migrated_app["prep-cmd"][0]["elevated"].is_boolean());
  EXPECT_EQ(migrated_app["exit-timeout"], 5);
  EXPECT_EQ(migrated_app["scale-factor"], 125);

  const auto &apps = parsed_proc->get_apps();
  const auto migrated_ctx = std::find_if(apps.begin(), apps.end(), [](const auto &app) {
    return app.name == "Legacy App";
  });

  ASSERT_NE(migrated_ctx, apps.end());
  EXPECT_FALSE(migrated_ctx->uuid.empty());
  EXPECT_TRUE(migrated_ctx->allow_client_commands);
  EXPECT_TRUE(migrated_ctx->auto_detach);
  EXPECT_TRUE(migrated_ctx->wait_all);
  EXPECT_TRUE(migrated_ctx->virtual_display);
  EXPECT_TRUE(migrated_ctx->terminate_on_pause);
  EXPECT_EQ(migrated_ctx->scale_factor, 125);
  EXPECT_EQ(migrated_ctx->exit_timeout, std::chrono::seconds(5));
  EXPECT_EQ(migrated_ctx->last_launched, 1710000000);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, LegacyBundledDesktopGetsExplicitMirrorSemanticOnlyForExactStockShape) {
  const auto file_path = test_paths::root() / "legacy_desktop_mirror_migration.json";
  const nlohmann::json legacy_apps = {
    {"version", 9},
    {"apps", {
      {
        {"name", "Desktop"},
        {"uuid", "11111111-1111-4111-8111-111111111111"},
        {"image-path", "desktop.png"},
        {"allow-client-commands", false}
      },
      {
        {"name", "Desktop"},
        {"uuid", "22222222-2222-4222-8222-222222222222"},
        {"image-path", "custom-desktop.png"},
        {"cmd", "launch-custom-desktop"},
        {"allow-client-commands", false}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), legacy_apps.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(migrated_tree["version"], 15);
  EXPECT_TRUE(migrated_tree["apps"][0].value("desktop-mirror", false));
  EXPECT_FALSE(migrated_tree["apps"][1].contains("desktop-mirror"));

  const auto &apps = parsed_proc->get_apps();
  const auto stock = std::find_if(apps.begin(), apps.end(), [](const auto &app) {
    return app.uuid == "11111111-1111-4111-8111-111111111111";
  });
  const auto custom = std::find_if(apps.begin(), apps.end(), [](const auto &app) {
    return app.uuid == "22222222-2222-4222-8222-222222222222";
  });
  ASSERT_NE(stock, apps.end());
  ASSERT_NE(custom, apps.end());
  EXPECT_TRUE(stock->desktop_mirror);
  EXPECT_FALSE(custom->desktop_mirror);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, VersionTenAndElevenCatalogsRepairOnlyTheExactLegacyBundledDesktop) {
  for (const int input_version : {10, 11}) {
    const auto file_path = test_paths::root() /
                           ("v" + std::to_string(input_version) + "_legacy_desktop_mirror_migration.json");
    const nlohmann::json legacy_apps = {
      {"version", input_version},
      {"apps", {
        {
          {"name", "Desktop"},
          {"uuid", "1B198836-52DF-F804-2E0A-7FA204BFA52F"},
          {"image-path", "desktop.png"},
          {"prep-cmd", nlohmann::json::array()}
        },
        {
          {"name", "Desktop"},
          {"uuid", "22222222-2222-4222-8222-222222222222"},
          {"image-path", "desktop.png"},
          {"allow-client-commands", true}
        },
        {
          {"name", "Desktop"},
          {"uuid", "33333333-3333-4333-8333-333333333333"},
          {"image-path", "desktop.png"},
          {"desktop-mirror", false}
        },
        {
          {"name", "Desktop"},
          {"uuid", "44444444-4444-4444-8444-444444444444"},
          {"image-path", "desktop.png"},
          {"virtual-display", "false"}
        },
        {
          {"name", "Desktop"},
          {"uuid", "55555555-5555-4555-8555-555555555555"},
          {"image-path", "desktop.png"},
          {"allow-client-commands", "false"}
        }
      }}
    };

    ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), legacy_apps.dump(2)), 0);
    auto parsed_proc = proc::parse(file_path.string());
    ASSERT_TRUE(parsed_proc.has_value());

    const auto first_payload = file_handler::read_file(file_path.string().c_str());
    const auto migrated_tree = nlohmann::json::parse(first_payload);
    EXPECT_EQ(migrated_tree["version"], 15);
    EXPECT_TRUE(migrated_tree["apps"][0].value("desktop-mirror", false));
    EXPECT_FALSE(migrated_tree["apps"][1].contains("desktop-mirror"));
    EXPECT_FALSE(migrated_tree["apps"][2].value("desktop-mirror", true));
    EXPECT_FALSE(migrated_tree["apps"][3].value("desktop-mirror", true));
    EXPECT_FALSE(migrated_tree["apps"][4].value("desktop-mirror", true));

    const auto &apps = parsed_proc->get_apps();
    const auto desktop_mirror_for = [&apps](const std::string &uuid) {
      const auto app = std::find_if(apps.begin(), apps.end(), [&uuid](const auto &candidate) {
        return candidate.uuid == uuid;
      });
      return app != apps.end() && app->desktop_mirror;
    };
    EXPECT_TRUE(desktop_mirror_for("1B198836-52DF-F804-2E0A-7FA204BFA52F"));
    EXPECT_FALSE(desktop_mirror_for("22222222-2222-4222-8222-222222222222"));
    EXPECT_FALSE(desktop_mirror_for("33333333-3333-4333-8333-333333333333"));
    EXPECT_FALSE(desktop_mirror_for("44444444-4444-4444-8444-444444444444"));
    EXPECT_FALSE(desktop_mirror_for("55555555-5555-4555-8555-555555555555"));

    auto parsed_again = proc::parse(file_path.string());
    ASSERT_TRUE(parsed_again.has_value());
    EXPECT_EQ(file_handler::read_file(file_path.string().c_str()), first_payload);

    std::filesystem::remove(file_path);
  }
}

TEST(ProcessMigrationTests, MigratesOnlyExactLegacyHeroicImportsAndIsIdempotent) {
  const auto file_path = test_paths::root() / "legacy_heroic_launch_migration.json";
  const nlohmann::json legacy_apps = {
    {"version", 10},
    {"apps", {
      {
        {"name", "Epic Title"},
        {"uuid", "11111111-1111-4111-8111-111111111111"},
        {"source", "heroic"},
        {"detached", {"setsid heroic heroic://launch/epic/Snow"}},
        {"image-path", "/preserved/epic.png"},
        {"game-category", "cinematic"},
        {"virtual-display", true}
      },
      {
        {"name", "GOG Title"},
        {"uuid", "22222222-2222-4222-8222-222222222222"},
        {"source", "heroic"},
        {"detached", {"setsid flatpak run com.heroicgameslauncher.hgl heroic://launch/gog/1207658930"}},
        {"custom-field", "preserved"}
      },
      {
        {"name", "Manual Lookalike"},
        {"uuid", "33333333-3333-4333-8333-333333333333"},
        {"source", "manual"},
        {"detached", {"setsid heroic heroic://launch/epic/Manual"}}
      },
      {
        {"name", "Mixed Heroic Commands"},
        {"uuid", "44444444-4444-4444-8444-444444444444"},
        {"source", "heroic"},
        {"detached", {
          "setsid heroic heroic://launch/epic/Mixed",
          "notify-send preserved"
        }}
      },
      {
        {"name", "Custom Heroic Command"},
        {"uuid", "55555555-5555-4555-8555-555555555555"},
        {"source", "heroic"},
        {"detached", {"heroic heroic://launch/epic/Custom"}}
      },
      {
        {"name", "Flatpak Query Candidate"},
        {"uuid", "66666666-6666-4666-8666-666666666666"},
        {"source", "heroic"},
        {"detached", {
          "setsid flatpak run com.heroicgameslauncher.hgl --no-gui --no-sandbox "
          "'heroic://launch?appName=QueryCandidate&runner=legendary'"
        }},
        {"heroic-app-name", "QueryCandidate"},
        {"heroic-store", "epic"},
        {"heroic-runner", "legendary"},
        {"heroic-install", "flatpak"},
        {"prep-cmd", {{{"do", "notify-send preserved"}, {"undo", "notify-send restored"}}}},
        {"custom-field", "preserved-query"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), legacy_apps.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto first_payload = file_handler::read_file(file_path.string().c_str());
  const auto migrated_tree = nlohmann::json::parse(first_payload);
  EXPECT_EQ(migrated_tree["version"], 15);
  ASSERT_EQ(migrated_tree["apps"].size(), 6u);

  const auto &epic = migrated_tree["apps"][0];
  EXPECT_EQ(epic["uuid"], "11111111-1111-4111-8111-111111111111");
  EXPECT_EQ(epic["image-path"], "/preserved/epic.png");
  EXPECT_EQ(epic["game-category"], "cinematic");
  EXPECT_TRUE(epic["virtual-display"].get<bool>());
  EXPECT_EQ(epic["detached"][0],
    "setsid heroic --no-gui --no-sandbox 'heroic://launch?appName=Snow&runner=legendary'");
  EXPECT_EQ(epic["heroic-app-name"], "Snow");
  EXPECT_EQ(epic["heroic-store"], "epic");
  EXPECT_EQ(epic["heroic-runner"], "legendary");
  EXPECT_EQ(epic["heroic-install"], "native");

  const auto &gog = migrated_tree["apps"][1];
  EXPECT_EQ(gog["custom-field"], "preserved");
  EXPECT_EQ(gog["detached"][0],
    "setsid flatpak run com.heroicgameslauncher.hgl "
    "'heroic://launch?appName=1207658930&runner=gog'");
  EXPECT_EQ(gog["heroic-install"], "flatpak");

  EXPECT_EQ(migrated_tree["apps"][2]["detached"], legacy_apps["apps"][2]["detached"]);
  EXPECT_FALSE(migrated_tree["apps"][2].contains("heroic-app-name"));
  EXPECT_EQ(migrated_tree["apps"][3]["detached"], legacy_apps["apps"][3]["detached"]);
  EXPECT_FALSE(migrated_tree["apps"][3].contains("heroic-app-name"));
  EXPECT_EQ(migrated_tree["apps"][4]["detached"], legacy_apps["apps"][4]["detached"]);
  EXPECT_FALSE(migrated_tree["apps"][4].contains("heroic-app-name"));

  const auto &query = migrated_tree["apps"][5];
  EXPECT_EQ(query["uuid"], "66666666-6666-4666-8666-666666666666");
  EXPECT_EQ(query["custom-field"], "preserved-query");
  EXPECT_EQ(query["detached"][0],
    "setsid flatpak run com.heroicgameslauncher.hgl "
    "'heroic://launch?appName=QueryCandidate&runner=legendary'");
  ASSERT_EQ(query["prep-cmd"].size(), 1u);
  EXPECT_EQ(query["prep-cmd"][0], legacy_apps["apps"][5]["prep-cmd"][0]);

  auto parsed_again = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_again.has_value());
  EXPECT_EQ(file_handler::read_file(file_path.string().c_str()), first_payload);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, GivesOnlyTheImagelessHeroicLauncherItsBundledPoster) {
  const auto file_path = test_paths::root() / "v13_heroic_launcher_image_migration.json";
  const nlohmann::json apps = {
    {"version", 13},
    {"apps", {
      {
        {"name", "Heroic"},
        {"uuid", "88888888-8888-4888-8888-888888888881"},
        {"source", "heroic"},
        {"cmd", ""},
        {"detached", {"setsid heroic"}}
      },
      {
        {"name", "Heroic Flatpak"},
        {"uuid", "88888888-8888-4888-8888-888888888882"},
        {"source", "heroic"},
        {"detached", {"setsid flatpak run com.heroicgameslauncher.hgl"}},
        {"image-path", " "}
      },
      {
        {"name", "Heroic With Art"},
        {"uuid", "88888888-8888-4888-8888-888888888883"},
        {"source", "heroic"},
        {"detached", {"setsid heroic"}},
        {"image-path", "/preserved/heroic-art.png"}
      },
      {
        {"name", "Imported Heroic Game"},
        {"uuid", "88888888-8888-4888-8888-888888888884"},
        {"source", "heroic"},
        {"detached", {"setsid heroic --no-gui --no-sandbox 'heroic://launch?appName=Snow&runner=legendary'"}},
        {"heroic-app-name", "Snow"},
        {"heroic-store", "epic"},
        {"heroic-runner", "legendary"},
        {"heroic-install", "native"}
      },
      {
        {"name", "Heroic"},
        {"uuid", "88888888-8888-4888-8888-888888888885"},
        {"source", "manual"},
        {"detached", {"setsid heroic"}}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto first_payload = file_handler::read_file(file_path.string().c_str());
  const auto migrated_tree = nlohmann::json::parse(first_payload);
  EXPECT_EQ(migrated_tree["version"], 15);
  ASSERT_EQ(migrated_tree["apps"].size(), 5u);
  EXPECT_EQ(migrated_tree["apps"][0]["image-path"], "heroic.png");
  EXPECT_EQ(migrated_tree["apps"][1]["image-path"], "heroic.png");
  EXPECT_EQ(migrated_tree["apps"][2]["image-path"], "/preserved/heroic-art.png");
  EXPECT_FALSE(migrated_tree["apps"][3].contains("image-path"));
  EXPECT_FALSE(migrated_tree["apps"][4].contains("image-path"));

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto launcher = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.uuid == "88888888-8888-4888-8888-888888888881";
  });
  ASSERT_NE(launcher, parsed_apps.end());
  EXPECT_EQ(launcher->image_path, "heroic.png");

  auto parsed_again = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_again.has_value());
  EXPECT_EQ(file_handler::read_file(file_path.string().c_str()), first_payload);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, MigratesVersionTwelveFlatpakHeroicPathWithoutScannerMetadata) {
  const auto file_path = test_paths::root() / "v12_heroic_launch_migration.json";
  const nlohmann::json legacy_apps = {
    {"version", 12},
    {"apps", {
      {
        {"name", "Alan Wake 2"},
        {"uuid", "77777777-7777-4777-8777-777777777777"},
        {"source", "heroic"},
        {"detached", {
          "setsid flatpak run com.heroicgameslauncher.hgl "
          "heroic://launch/epic/dc9d2e595d0e4650b35d659f90d41059"
        }},
        {"image-path", "/preserved/custom-art.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), legacy_apps.dump(2)), 0);
  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto first_payload = file_handler::read_file(file_path.string().c_str());
  const auto migrated_tree = nlohmann::json::parse(first_payload);
  EXPECT_EQ(migrated_tree["version"], 15);
  ASSERT_EQ(migrated_tree["apps"].size(), 1u);
  const auto &alan_wake = migrated_tree["apps"][0];
  EXPECT_EQ(alan_wake["uuid"], "77777777-7777-4777-8777-777777777777");
  EXPECT_EQ(alan_wake["image-path"], "/preserved/custom-art.png");
  EXPECT_EQ(alan_wake["detached"][0],
    "setsid flatpak run com.heroicgameslauncher.hgl "
    "'heroic://launch?appName=dc9d2e595d0e4650b35d659f90d41059&runner=legendary'");
  EXPECT_EQ(alan_wake["heroic-app-name"], "dc9d2e595d0e4650b35d659f90d41059");
  EXPECT_EQ(alan_wake["heroic-store"], "epic");
  EXPECT_EQ(alan_wake["heroic-runner"], "legendary");
  EXPECT_EQ(alan_wake["heroic-install"], "flatpak");

  auto parsed_again = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_again.has_value());
  EXPECT_EQ(file_handler::read_file(file_path.string().c_str()), first_payload);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParseNormalizesSteamBigPictureLaunchAndAddsCleanupUndo) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_big_picture_normalization.json";

  const nlohmann::json apps = {
    {"version", 2},
    {"apps", {
      {
        {"name", "Steam Big Picture"},
        {"uuid", "steam-big-picture-test"},
        {"cmd", ""},
        {"detached", {"setsid steam -gamepadui"}},
        {"prep-cmd", nlohmann::json::array()},
        {"env", {
          {"MANGOHUD", "1"},
          {"MANGOHUD_CONFIG", "fps_limit=60"}
        }},
        {"image-path", "./assets/steam.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Steam Big Picture";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->detached.size(), 1);
  EXPECT_EQ(steam_ctx->detached.front(), "setsid steam -gamepadui");
  EXPECT_TRUE(steam_ctx->cmd.empty());
  ASSERT_FALSE(steam_ctx->prep_cmds.empty());
  EXPECT_EQ(steam_ctx->prep_cmds.back().undo_cmd, expected_steam_shutdown_command());
  EXPECT_TRUE(steam_ctx->env_vars.empty());

  std::filesystem::remove(file_path);
}

#ifdef __linux__
TEST(ProcessMigrationTests, ParseDoesNotAddSteamBigPicturePrelaunchShutdownForLinuxCage) {
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = true;

  const auto file_path = test_paths::root() / "steam_big_picture_cage_prelaunch_shutdown.json";

  const nlohmann::json apps = {
    {"version", 2},
    {"apps", {
      {
        {"name", "Steam Big Picture"},
        {"uuid", "steam-big-picture-cage-prelaunch"},
        {"cmd", ""},
        {"detached", {"setsid steam -gamepadui"}},
        {"prep-cmd", nlohmann::json::array()},
        {"image-path", "./assets/steam.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Steam Big Picture";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->prep_cmds.size(), 1);
  EXPECT_TRUE(steam_ctx->prep_cmds.front().do_cmd.empty());
  EXPECT_EQ(steam_ctx->prep_cmds.front().undo_cmd, expected_steam_shutdown_command());

  std::filesystem::remove(file_path);
}
#endif

TEST(ProcessMigrationTests, ParseStripsSteamBigPictureMangoHudEvenWithExistingCleanupUndo) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_big_picture_existing_cleanup.json";

  const nlohmann::json apps = {
    {"version", 2},
    {"apps", {
      {
        {"name", "Steam Big Picture"},
        {"uuid", "steam-big-picture-existing-cleanup"},
        {"cmd", ""},
        {"detached", {"setsid steam steam://open/bigpicture"}},
        {"prep-cmd", {{
          {"undo", "setsid steam steam://close/bigpicture"}
        }}},
        {"env", {
          {"MANGOHUD", "1"},
          {"MANGOHUD_DLSYM", "1"},
          {"MANGOHUD_CONFIG", "fps_limit=60"}
        }},
        {"image-path", "./assets/steam.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Steam Big Picture";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->prep_cmds.size(), 1);
  EXPECT_EQ(steam_ctx->prep_cmds.front().undo_cmd, expected_steam_shutdown_command());
  EXPECT_TRUE(steam_ctx->env_vars.empty());

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParseNormalizesSteamLibraryLaunchAndAddsShutdownUndo) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_library_launch_normalization.json";

  const nlohmann::json apps = {
    {"version", 2},
    {"apps", {
      {
        {"name", "Indiana Jones and the Great Circle"},
        {"uuid", "steam-library-normalization-test"},
        {"cmd", ""},
        {"detached", {"setsid steam steam://rungameid/2677660"}},
        {"prep-cmd", nlohmann::json::array()},
        {"source", "steam"},
        {"steam-appid", "2677660"},
        {"image-path", "./assets/indiana.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Indiana Jones and the Great Circle";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->detached.size(), 1);
  EXPECT_EQ(steam_ctx->detached.front(), "setsid steam steam://rungameid/2677660");
  ASSERT_FALSE(steam_ctx->prep_cmds.empty());
  EXPECT_EQ(steam_ctx->prep_cmds.back().undo_cmd, expected_steam_shutdown_command());
  EXPECT_EQ(steam_ctx->steam_appid, "2677660");
  EXPECT_EQ(steam_ctx->source, "steam");

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(migrated_tree["version"], 15);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParseNormalizesCurrentSteamLibraryLaunchWithoutBigPicture) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_library_current_launch_normalization.json";

  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {
      {
        {"name", "Resident Evil 2"},
        {"uuid", "steam-library-current-normalization-test"},
        {"cmd", ""},
        {"detached", {
          "setsid steam -gamepadui",
          "setsid bash -lc \"sleep 6; steam steam://rungameid/883710 >/dev/null 2>&1 || true; sleep 4; exec steam -applaunch 883710 >/dev/null 2>&1 || true\""
        }},
        {"prep-cmd", {{
          {"undo", "setsid steam -shutdown"}
        }}},
        {"source", "steam"},
        {"steam-appid", "883710"},
        {"image-path", "./assets/resident-evil-2.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Resident Evil 2";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->detached.size(), 1);
  EXPECT_EQ(steam_ctx->detached.front(), "setsid steam steam://rungameid/883710");
  ASSERT_EQ(steam_ctx->prep_cmds.size(), 1);
  EXPECT_EQ(steam_ctx->prep_cmds.front().undo_cmd, expected_steam_shutdown_command());

  const auto parsed_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(parsed_tree["version"], 15);

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, GeneratedSteamUndoIsCanonical) {
  EXPECT_EQ(proc::canonical_steam_shutdown_undo(), expected_steam_shutdown_command());
  // ReviewedImportRoutes also checks the undo saved by both real HTTP import paths.
  const auto process = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(process.empty());
  EXPECT_EQ(process.find("{\"undo\", \"setsid steam -shutdown\"}"), std::string::npos);
  EXPECT_NE(process.find("{\"undo\", canonical_steam_shutdown_undo()}"), std::string::npos);
}

TEST(ProcessMigrationTests, CanonicalUndoParsesWithoutUpgradeLog) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_library_canonical_undo.json";
  const auto apps_with_undo = [](const std::string &undo) {
    return nlohmann::json {
      {"version", 8},
      {"apps", {
        {
          {"name", "Control"},
          {"uuid", "steam-library-canonical-undo-test"},
          {"cmd", ""},
          {"detached", {"setsid steam steam://rungameid/870780"}},
          {"prep-cmd", {{{"undo", undo}}}},
          {"source", "steam"},
          {"steam-appid", "870780"},
        }
      }}
    };
  };
  const auto parsed_undo = [&file_path]() {
    auto parsed = proc::parse(file_path.string());
    if (!parsed) {
      return std::string {};
    }
    const auto &apps = parsed->get_apps();
    const auto control = std::find_if(apps.begin(), apps.end(), [](const auto &app) {
      return app.name == "Control";
    });
    return control == apps.end() || control->prep_cmds.empty() ? std::string {} : control->prep_cmds.back().undo_cmd;
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps_with_undo(proc::canonical_steam_shutdown_undo()).dump(2)), 0);
  {
    test_log_capture_t log;
    EXPECT_EQ(parsed_undo(), expected_steam_shutdown_command());
    EXPECT_EQ(log.text().find("upgraded Steam"), std::string::npos) << log.text();
  }

  // An apps.json an older Polaris wrote is still upgraded in memory, without a line at info on each
  // read, which is every session's end and every start.
  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps_with_undo("setsid steam -shutdown").dump(2)), 0);
  {
    test_log_capture_t log;
    EXPECT_EQ(parsed_undo(), expected_steam_shutdown_command());
    EXPECT_EQ(log.text().find("Info: process: upgraded Steam"), std::string::npos) << log.text();
  }
  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParseDefaultsSteamLibraryLaunchModeToDirect) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_library_default_direct_launch_mode.json";

  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {
      {
        {"name", "Portal"},
        {"uuid", "steam-library-default-direct-launch-mode"},
        {"cmd", ""},
        {"detached", {
          "setsid steam -gamepadui",
          "setsid bash -lc \"sleep 6; steam steam://rungameid/400 >/dev/null 2>&1 || true; sleep 4; exec steam -applaunch 400 >/dev/null 2>&1 || true\""
        }},
        {"prep-cmd", {{
          {"undo", "setsid steam -shutdown"}
        }}},
        {"source", "steam"},
        {"steam-appid", "400"},
        {"image-path", "./assets/portal.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Portal";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  EXPECT_EQ(steam_ctx->steam_launch_mode, "direct");
  ASSERT_EQ(steam_ctx->detached.size(), 1);
  EXPECT_EQ(steam_ctx->detached.front(), "setsid steam steam://rungameid/400");

  std::filesystem::remove(file_path);
}

// Hades has three launch options, and Steam asks which one to start. No command is known to skip that
// without a setting of the player's changing, so the launch stays Steam's own and only says so.
TEST(ProcessMigrationTests, SteamTitleWithSeveralLaunchOptionsKeepsItsLaunchCommand) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_title_several_launch_options.json";
  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {
      {
        {"name", "Hades"},
        {"uuid", "steam-title-several-launch-options"},
        {"cmd", ""},
        {"detached", {"setsid steam steam://rungameid/1145360"}},
        {"source", "steam"},
        {"steam-appid", "1145360"}
      }
    }}
  };
  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());
  const auto &parsed_apps = parsed_proc->get_apps();
  const auto hades = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Hades";
  });
  ASSERT_NE(hades, parsed_apps.end());
  EXPECT_EQ(hades->steam_launch_mode, "direct");
  ASSERT_EQ(hades->detached.size(), 1);
  EXPECT_EQ(hades->detached.front(), "setsid steam steam://rungameid/1145360");
  // Launching touches no Steam setting: not localconfig.vdf, not a launch option, not the dialog's choice.
  for (const auto &command : hades->detached) {
    EXPECT_EQ(command.find("localconfig"), std::string::npos);
    EXPECT_EQ(command.find("/dialog"), std::string::npos);
    EXPECT_EQ(command.find("/option"), std::string::npos);
  }

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParseHonorsExplicitSteamLibraryBigPictureLaunchMode) {
#ifdef __linux__
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = false;
#endif

  const auto file_path = test_paths::root() / "steam_library_big_picture_launch_mode.json";

  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {
      {
        {"name", "Resident Evil 2"},
        {"uuid", "steam-library-big-picture-launch-mode"},
        {"cmd", ""},
        {"detached", {"setsid steam steam://rungameid/883710"}},
        {"prep-cmd", {{
          {"undo", "setsid steam -shutdown"}
        }}},
        {"source", "steam"},
        {"steam-appid", "883710"},
        {"steam-launch-mode", "big-picture"},
        {"image-path", "./assets/resident-evil-2.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Resident Evil 2";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  EXPECT_EQ(steam_ctx->steam_launch_mode, "big-picture");
  ASSERT_EQ(steam_ctx->detached.size(), 2);
  EXPECT_EQ(steam_ctx->detached[0], "setsid steam -gamepadui");
  EXPECT_EQ(
    steam_ctx->detached[1],
    "setsid bash -lc \"sleep 6; steam steam://rungameid/883710 >/dev/null 2>&1 || true; sleep 4; exec steam -applaunch 883710 >/dev/null 2>&1 || true\""
  );

  std::filesystem::remove(file_path);
}

#ifdef __linux__
TEST(ProcessMigrationTests, ParseDoesNotAddSteamLibraryPrelaunchShutdownForLinuxCage) {
  linux_cage_compositor_guard_t guard;
  config::video.linux_display.use_cage_compositor = true;

  const auto file_path = test_paths::root() / "steam_library_cage_prelaunch_shutdown.json";

  const nlohmann::json apps = {
    {"version", 2},
    {"apps", {
      {
        {"name", "Indiana Jones and the Great Circle"},
        {"uuid", "steam-library-cage-prelaunch"},
        {"cmd", ""},
        {"detached", {"setsid steam steam://rungameid/2677660"}},
        {"prep-cmd", nlohmann::json::array()},
        {"source", "steam"},
        {"steam-appid", "2677660"},
        {"image-path", "./assets/indiana.png"}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto steam_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Indiana Jones and the Great Circle";
  });

  ASSERT_NE(steam_ctx, parsed_apps.end());
  ASSERT_EQ(steam_ctx->detached.size(), 1);
  EXPECT_EQ(steam_ctx->detached.front(), "setsid steam steam://rungameid/2677660");
  ASSERT_EQ(steam_ctx->prep_cmds.size(), 1);
  EXPECT_TRUE(steam_ctx->prep_cmds.front().do_cmd.empty());
  EXPECT_EQ(steam_ctx->prep_cmds.front().undo_cmd, expected_steam_shutdown_command());

  std::filesystem::remove(file_path);
}

TEST(ProcessMigrationTests, ParsePreservesLutrisImportMetadataAndSource) {
  const auto file_path = test_paths::root() / "lutris_import_metadata.json";

  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {{
      {"name", "Lutris Game"},
      {"uuid", "a4a9a18a-3898-4b34-9e3d-21a7a9647712"},
      {"source", "lutris"},
      {"lutris-slug", "lutris-game"},
      {"lutris-runner", "wine"},
      {"detached", {"setsid lutris lutris:rungame/lutris-game"}},
      {"gamepad", "ds5"},
      {"game-category", "cinematic"},
      {"auto-detach", true},
      {"wait-all", true},
      {"exit-timeout", 5}
    }}}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  ASSERT_TRUE(migrated_tree.contains("apps"));
  ASSERT_EQ(migrated_tree["apps"].size(), 1);
  const auto &migrated_app = migrated_tree["apps"][0];
  EXPECT_EQ(migrated_app["source"], "lutris");
  EXPECT_EQ(migrated_app["lutris-slug"], "lutris-game");
  EXPECT_EQ(migrated_app["lutris-runner"], "wine");

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto lutris_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "Lutris Game";
  });

  ASSERT_NE(lutris_ctx, parsed_apps.end());
  EXPECT_EQ(lutris_ctx->source, "lutris");
  EXPECT_EQ(lutris_ctx->gamepad, "ds5");
  EXPECT_EQ(lutris_ctx->game_category, "cinematic");
  ASSERT_EQ(lutris_ctx->detached.size(), 1);
  EXPECT_EQ(lutris_ctx->detached[0], "setsid lutris lutris:rungame/lutris-game");
}

TEST(ProcessMigrationTests, ParsePreservesLutrisGamesWithoutAddingAnUnrequestedLauncher) {
  const auto file_path = test_paths::root() / "lutris_launcher_migration.json";

  const nlohmann::json apps = {
    {"version", 7},
    {"apps", {{
      {"name", "Black Myth: Wukong"},
      {"uuid", "45cb1d9d-90d3-6023-0800-457901181759"},
      {"source", "lutris"},
      {"lutris-slug", "black-myth-wukong"},
      {"detached", {"setsid lutris lutris:rungame/black-myth-wukong"}},
      {"auto-detach", true},
      {"wait-all", true},
      {"exit-timeout", 5}
    }}}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(migrated_tree["version"], 15);
  ASSERT_TRUE(migrated_tree.contains("apps"));

  const auto &migrated_apps = migrated_tree.at("apps");
  ASSERT_EQ(migrated_apps.size(), 1u);
  for (const auto *key : {"name", "uuid", "source", "lutris-slug", "detached"})
    EXPECT_EQ(migrated_apps.at(0).at(key), apps.at("apps").at(0).at(key));
  const auto &published = parsed_proc->get_apps();
  EXPECT_TRUE(std::any_of(published.begin(), published.end(), [&](const auto &app) {
    return app.uuid == apps.at("apps").at(0).at("uuid").get<std::string>() && app.name == "Black Myth: Wukong";
  }));
  EXPECT_FALSE(std::any_of(published.begin(),published.end(),[](const auto &app) { return app.name == "Lutris"; }));

  std::filesystem::remove(file_path);
}

// SB-5: polaris-gamescope-session hardwire unwraps to mode-neutral steam-appid launches.
// Big Picture may keep the session helper; library games must not.
TEST(ProcessMigrationTests, ParseUnwrapsPolarisHdrSessionLibraryHardwire) {
  const auto file_path = test_paths::root() / "sb5_unwrap_hdr_session.json";

  const nlohmann::json apps = {
    {"version", 8},
    {"apps", {
      {
        {"name", "ARMORED CORE VI"},
        {"uuid", "5D6418F1-9D9A-DC0B-FE8A-8A70B7DA88CB"},
        {"cmd", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session wait"},
        {"auto-detach", false},
        {"wait-all", true},
        {"source", "polaris-gamescope-session"},
        {"prep-cmd", {{
          {"do", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session start 1888160"},
          {"undo", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session stop"}
        }}}
      },
      {
        {"name", "Steam Big Picture"},
        {"uuid", "282A8EBA-DA08-6226-D08E-AEB756AEEF04"},
        {"cmd", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session wait"},
        {"auto-detach", false},
        {"prep-cmd", {{
          {"do", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session start"},
          {"undo", "/nix/store/fake-polaris-gamescope-session/bin/polaris-gamescope-session stop"}
        }}}
      }
    }}
  };

  ASSERT_EQ(file_handler::write_file(file_path.string().c_str(), apps.dump(2)), 0);

  auto parsed_proc = proc::parse(file_path.string());
  ASSERT_TRUE(parsed_proc.has_value());

  const auto migrated_tree = nlohmann::json::parse(file_handler::read_file(file_path.string().c_str()));
  EXPECT_EQ(migrated_tree["version"], 15);

  const auto &migrated_apps = migrated_tree["apps"];
  const auto lib_app = std::find_if(migrated_apps.begin(), migrated_apps.end(), [](const auto &app) {
    return app.value("name", "") == "ARMORED CORE VI";
  });
  ASSERT_NE(lib_app, migrated_apps.end());
  EXPECT_EQ((*lib_app)["source"], "steam");
  EXPECT_EQ((*lib_app)["steam-appid"], "1888160");
  ASSERT_TRUE((*lib_app).contains("detached"));
  ASSERT_EQ((*lib_app)["detached"].size(), 1);
  // No setsid: the prefix is carried over from the command being replaced, and
  // the polaris-gamescope-session wrapper this fixture unwraps has none.
  EXPECT_EQ((*lib_app)["detached"][0], "steam steam://rungameid/1888160");
  EXPECT_TRUE((*lib_app).value("cmd", "").empty() || (*lib_app)["cmd"] == "");

  const auto bp_app = std::find_if(migrated_apps.begin(), migrated_apps.end(), [](const auto &app) {
    return app.value("name", "") == "Steam Big Picture";
  });
  ASSERT_NE(bp_app, migrated_apps.end());
  // Optional BP entry may keep polaris-gamescope-session shell.
  EXPECT_NE(bp_app->value("cmd", "").find("polaris-gamescope-session"), std::string::npos);

  const auto &parsed_apps = parsed_proc->get_apps();
  const auto lib_ctx = std::find_if(parsed_apps.begin(), parsed_apps.end(), [](const auto &app) {
    return app.name == "ARMORED CORE VI";
  });
  ASSERT_NE(lib_ctx, parsed_apps.end());
  EXPECT_EQ(lib_ctx->steam_appid, "1888160");
  EXPECT_EQ(lib_ctx->source, "steam");
  ASSERT_EQ(lib_ctx->detached.size(), 1);
  EXPECT_EQ(lib_ctx->detached.front(), "steam steam://rungameid/1888160");
  EXPECT_TRUE(lib_ctx->cmd.empty());
  // No polaris-gamescope-session left in prep for library game.
  EXPECT_TRUE(std::none_of(lib_ctx->prep_cmds.begin(), lib_ctx->prep_cmds.end(), [](const auto &cmd) {
    return cmd.do_cmd.find("polaris-gamescope-session") != std::string::npos ||
           cmd.undo_cmd.find("polaris-gamescope-session") != std::string::npos;
  }));

  std::filesystem::remove(file_path);
}
#endif

TEST(ProcConfiguredCommandWaitContract, CommandsRunUnderTheLifecycleLockWaitWithABound) {
  // Prep and undo commands run synchronously on the thread holding the session
  // lifecycle lock, so a bare child.wait() on either freezes launch, resume,
  // stop, and every status query behind it. Both go through a bounded helper.
  // The resume and pause state commands deliberately do not: they run on a
  // detached thread holding no lock, where taking a long time blocks nothing.
  const auto source = read_source_file_for_contract("src/process.cpp");

  // Pinned on the helper's name alone. #450 changed it from void to bool so
  // callers can see a timeout, and the old pin carried the return type, so
  // reporting more about the wait read here as having removed the wait.
  const auto helper = source.find("wait_for_configured_command(");
  ASSERT_NE(helper, std::string::npos);

  // The helper polls rather than calling child::wait_for(), which Boost marks
  // deprecated as unreliable and which -Werror builds reject outright.
  EXPECT_EQ(source.find("child.wait_for("), std::string::npos);
  EXPECT_NE(source.find("child.running()", helper), std::string::npos);

  const auto prep_loop = source.find("Executing Do Cmd:");
  ASSERT_NE(prep_loop, std::string::npos);
  const auto undo_loop = source.find("Executing Undo Cmd:");
  ASSERT_NE(undo_loop, std::string::npos);

  // Each locked site reaches the helper before the next command's log line.
  const auto prep_wait = source.find("wait_for_configured_command(child, cmd.do_cmd", prep_loop);
  ASSERT_NE(prep_wait, std::string::npos);
  EXPECT_LT(prep_wait, source.find("Executing", prep_loop + 1));

  const auto undo_wait = source.find("wait_for_configured_command(child, cmd.undo_cmd", undo_loop);
  ASSERT_NE(undo_wait, std::string::npos);

  // Every bare wait that remains is explained as deliberately unbounded.
  for (auto at = source.find("child.wait()"); at != std::string::npos; at = source.find("child.wait()", at + 1)) {
    const auto line_start = source.rfind('\n', at);
    const auto preceding = source.substr(line_start > 200 ? line_start - 200 : 0, 200);
    const bool is_helper_reap = at > helper && at < source.find("void terminate_process_group(");
    EXPECT_TRUE(is_helper_reap || preceding.find("Unbounded on purpose") != std::string::npos)
      << "unexplained bare child.wait() at offset " << at;
  }
}

TEST(HdrReadinessWiringTests, ALaunchSettlesAGamescopeThatCannotSendHdrAsSdrBeforeAnythingReadsTheRequest) {
  // #799: the force file, the session helper's POLARIS_CLIENT_HDR, the Steam HDR variables and the
  // encoder probe all read enable_hdr. Each must see the producer's HDR state, not the request.
  const auto process = read_source_file_for_contract("src/process.cpp");
  const auto settle = process.find("stream_stats::update_hdr_policy(false, \"gamescope_build_not_hdr\", launch_session->device_name);");
  ASSERT_NE(settle, std::string::npos);
  const auto gate = process.rfind("if (!build.executable.empty() && !build.hdr_enabled(true)) {", settle);
  ASSERT_NE(gate, std::string::npos);
  const auto mark = process.find("launch_session->pyrowave_sdr_source = pyrowave_availability::sdr_source_e::gamescope_build;", gate);
  const auto hdr_request = process.find("if (launch_session->enable_hdr) {", gate);
  const auto demote_hdr = process.find("launch_session->enable_hdr = false;", gate);
  ASSERT_LT(mark, hdr_request);
  ASSERT_LT(hdr_request, demote_hdr);
  ASSERT_LT(demote_hdr, settle);
  // The capture offer applies to every client. Only an HDR request needs a downgrade.
  EXPECT_LT(settle, process.find('}', gate));
  const auto condition = process.rfind("if (gamescope_stream_session && !mirror_desktop_session) {", gate);
  ASSERT_NE(condition, std::string::npos);
  EXPECT_NE(process.substr(condition, gate - condition).find("platf::gamescope_build::resolve_default()"), std::string::npos);

  const auto force = process.find("/ \"polaris-gamescope-force\";", condition);
  const auto client_hdr = process.find("_env[\"POLARIS_CLIENT_HDR\"]");
  const auto validator = process.find("const auto encoder_probe_matches_session =", condition);
  const auto range_check = process.find("if (launch_session->enable_hdr &&", validator);
  const auto immediate_probe = process.find("video::probe_encoders(strict_session_encoder)", condition);
  const auto cage_probe = process.find("video::probe_encoders(strict_configured_encoder, save_successful_cache)", condition);
  ASSERT_NE(force, std::string::npos);
  ASSERT_NE(client_hdr, std::string::npos);
  ASSERT_NE(validator, std::string::npos);
  ASSERT_NE(range_check, std::string::npos);
  ASSERT_NE(immediate_probe, std::string::npos);
  ASSERT_NE(cage_probe, std::string::npos);
  EXPECT_LT(settle, force);
  EXPECT_LT(settle, client_hdr);
  EXPECT_LT(settle, range_check);
  EXPECT_LT(range_check, immediate_probe);
  EXPECT_LT(range_check, cage_probe);
  EXPECT_NE(process.find("!probe_failed && encoder_probe_matches_session()", immediate_probe), std::string::npos);
  EXPECT_NE(process.find("probe_status == 0 && encoder_probe_matches_session()", cage_probe), std::string::npos);
  // The one force-file write in process.cpp comes after the settlement.
  EXPECT_EQ(process.find("/ \"polaris-gamescope-force\";"), force);

  // The nested session helper settles the same way, so it cannot disagree with the launch.
  const auto helper = read_source_file_for_contract("nix/modules/polaris-gamescope-session.sh");
  const auto build = helper.find("polaris_session_build polaris-gamescope-session \"$want_hdr\" || exit 1");
  const auto demote = helper.find("if [ \"$want_hdr\" = 1 ] && [ \"$gs_hdr\" != 1 ]; then", build);
  const auto write = helper.find("printf '%s\\n' \"$want_hdr\" >\"$rt/polaris-gamescope-force\"");
  ASSERT_NE(build, std::string::npos);
  ASSERT_NE(demote, std::string::npos);
  ASSERT_NE(write, std::string::npos);
  EXPECT_LT(demote, write);
}

TEST(GamescopeNestedSessionContract, StartupUsesItsOwnVisibleTimeoutAndTheNixModuleExposesNoDeadOption) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto collapsed_source = collapse_whitespace(source);
  const auto options = read_source_file_for_contract("nix/modules/options.nix");

  EXPECT_EQ(
    source.find("if (gamescope_stream_session && launch_session->enable_hdr)"),
    std::string::npos
  );
  EXPECT_NE(source.find("constexpr auto nested_gamescope_start_timeout = 120s;"), std::string::npos);
  EXPECT_NE(
    collapsed_source.find(
      "const auto prep_timeout = critical_nested_session_prep ? nested_gamescope_start_timeout : _app.exit_timeout;"
    ),
    std::string::npos
  );
  EXPECT_NE(source.find("prep_output = stderr;"), std::string::npos);
  EXPECT_NE(source.find("Nested gamescope startup timed out after "), std::string::npos);
  EXPECT_EQ(options.find("injectApps"), std::string::npos);
}

TEST(GamescopeNestedSessionContract, FinalGeometryReachesTheHelperBeforePrepStarts) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto execute_start = source.find("int proc_t::execute_impl(");
  const auto execute_end = source.find("int proc_t::running()", execute_start);
  ASSERT_NE(execute_start, std::string::npos);
  ASSERT_NE(execute_end, std::string::npos);
  const auto execute = source.substr(execute_start, execute_end - execute_start);

  const auto width = execute.find("\"POLARIS_SESSION_TARGET_WIDTH\"");
  const auto height = execute.find("\"POLARIS_SESSION_TARGET_HEIGHT\"");
  const auto fps = execute.find("\"POLARIS_SESSION_TARGET_FPS\"");
  const auto prep = execute.find("for (; _app_prep_it != std::end(_app.prep_cmds);");
  ASSERT_NE(width, std::string::npos);
  ASSERT_NE(height, std::string::npos);
  ASSERT_NE(fps, std::string::npos);
  ASSERT_NE(prep, std::string::npos);
  EXPECT_LT(width, prep);
  EXPECT_LT(height, prep);
  EXPECT_LT(fps, prep);
}

TEST(HeadlessDongleContract, HeadlessDongleReachesTopologyPrepareWithoutAutoManageAlreadyOn) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto collapsed_source = collapse_whitespace(source);

  // headless_dongle self-configures inside prepare_for_stream(): that path calls
  // ensure_dongle_outputs_configured(), which auto-detects the connectors and is
  // what sets auto_manage_displays. Gating the call solely on auto_manage_displays
  // therefore made the mode unconfigurable from polaris.conf, because
  // apply_selection() is the only other place that sets the flag and the mode is
  // refused as a per-session override. The session still streamed, so the failure
  // was silent: no topology swap and no blanked panel.
  const auto guard = collapsed_source.find(
    "if (config::video.linux_display.auto_manage_displays || "
    "config::video.linux_display.stream_mode == \"headless_dongle\") {"
  );
  EXPECT_NE(guard, std::string::npos)
    << "headless_dongle must reach enable_streaming_display even when "
       "auto_manage_displays is still false, or the mode cannot self-configure";

  const auto call = collapsed_source.find("linux_display::enable_streaming_display(", guard);
  EXPECT_NE(call, std::string::npos);
}

TEST(GamescopeNestedSessionContract, TeardownGetsTheSameBudgetAndVisibilityAsStartup) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  const auto collapsed_source = collapse_whitespace(source);

  // Startup got a dedicated budget. Teardown was left on the app's exit-timeout,
  // which defaults to 5s, while the nested stop serially fences Steam, private
  // process groups, Xwayland, orphan sockets, and the runtime handoff. The old
  // 30s budget was also shorter than a measured full-session teardown, so the
  // caller could kill a healthy recovery transaction after its compositor fence
  // committed. Both halves of the lifecycle need their own honest visible
  // budget, with teardown still bounded well below startup.
  EXPECT_NE(source.find("constexpr auto nested_gamescope_stop_timeout = 60s;"), std::string::npos);
  EXPECT_NE(
    collapsed_source.find(
      "const auto undo_timeout = critical_nested_session_undo ? nested_gamescope_stop_timeout : _app.exit_timeout;"
    ),
    std::string::npos
  );
  EXPECT_NE(
    collapsed_source.find("wait_for_configured_command(child, cmd.undo_cmd, undo_timeout)"),
    std::string::npos
  );

  // A failed teardown must be as diagnosable as a failed startup. Without this
  // the undo inherits the app's output pipe and a nested stop failure is silent.
  EXPECT_NE(source.find("undo_output = stderr;"), std::string::npos);
  EXPECT_NE(source.find("nested gamescope teardown timed out after "), std::string::npos);
}

TEST(ProcessRuntimeConfigTests, ExactGenerationTerminationHonoursTheAppExitTimeout) {
#ifdef __linux__
  // An emulator writes its save when it gets SIGTERM; the grace decides whether the write
  // finishes or SIGKILL lands first. The shell below takes 1.5 s to leave after SIGTERM.
  const auto spawn_saver = [](const std::string &token) {
    const auto child = fork();
    if (child == 0) {
      setenv("POLARIS_SESSION_INSTANCE_ID", token.c_str(), 1);
      execl("/bin/sh", "sh", "-c", "trap 'sleep 1.5; exit 0' TERM; sleep 60 & wait $!; exit 0", static_cast<char *>(nullptr));
      _exit(127);
    }
    return child;
  };
  const auto wait_for_token = [](pid_t pid, const std::string &token) {
    const auto environ_path = "/proc/" + std::to_string(pid) + "/environ";
    for (int i = 0; i < 80; ++i) {
      std::ifstream in(environ_path, std::ios::binary);
      const std::string environ((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      if (environ.find("POLARIS_SESSION_INSTANCE_ID=" + token) != std::string::npos) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  };

  {
    const std::string token = "exit-timeout-generous-4243";
    const auto child = spawn_saver(token);
    linux_child_guard_t guard {child};
    ASSERT_GT(child, 0);
    ASSERT_TRUE(wait_for_token(child, token));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // the trap is armed by now
    const auto started = std::chrono::steady_clock::now();
    EXPECT_TRUE(proc::terminate_exact_generation_processes_for_tests(token, std::chrono::milliseconds(3000)));
    const auto elapsed = std::chrono::steady_clock::now() - started;
    int status = 0;
    EXPECT_EQ(guard.wait(&status, 0), child);
    EXPECT_TRUE(WIFEXITED(status)) << "a grace longer than the save should let the process leave on its own";
    if (WIFEXITED(status)) {
      EXPECT_EQ(WEXITSTATUS(status), 0);
    }
    EXPECT_GE(elapsed, std::chrono::milliseconds(1400));
  }

  {
    const std::string token = "exit-timeout-stingy-4244";
    const auto child = spawn_saver(token);
    linux_child_guard_t guard {child};
    ASSERT_GT(child, 0);
    ASSERT_TRUE(wait_for_token(child, token));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_TRUE(proc::terminate_exact_generation_processes_for_tests(token, std::chrono::milliseconds(500)));
    int status = 0;
    EXPECT_EQ(guard.wait(&status, 0), child);
    EXPECT_TRUE(WIFSIGNALED(status)) << "a grace shorter than the save ends in SIGKILL";
    if (WIFSIGNALED(status)) {
      EXPECT_EQ(WTERMSIG(status), SIGKILL);
    }
  }
#else
  GTEST_SKIP() << "Linux-only exact-generation termination";
#endif
}

TEST(ProcessEmulatorEntries, AnImportedEntryRunsTheFoldersEmulatorFileAndIsRefusedWhenItIsGone) {
  const auto root = test_paths::root() / "process_emulator_entries";
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  const auto appimage = root / "Eden.AppImage";
  {
    std::ofstream file(appimage);
    file << "x";
  }
  {
    std::ofstream sources(root / "library_sources.json");
    sources << nlohmann::json {
      {"version", 1},
      {"sources", nlohmann::json::array({
        {{"id", "folder-with-file"}, {"path", root.string()}, {"emulator", "eden"}, {"launcher", appimage.string()}, {"command", ""}, {"extensions", nlohmann::json::array()}},
        {{"id", "folder-file-gone"}, {"path", root.string()}, {"emulator", "eden"}, {"launcher", (root / "Gone.AppImage").string()}, {"command", ""}, {"extensions", nlohmann::json::array()}},
      })},
    }.dump();
  }
  const auto saved_apps_file = config::stream.file_apps;
  config::stream.file_apps = (root / "apps.json").string();
  auto restore = util::fail_guard([&]() {
    config::stream.file_apps = saved_apps_file;
  });

  proc::ctx_t game;
  game.name = "Game";
  game.source = "emulator";
  game.emulator = "eden";
  game.rom_path = "/roms/Game.xci";
  game.rom_folder = "folder-with-file";
  game.cmd = "eden -f -g '/roms/Game.xci'";

  const auto resolved = proc::resolve_emulator_entry_launch(game);
  ASSERT_TRUE(resolved.has_value());
  EXPECT_EQ(resolved->install.kind, emulator_library::install_e::launcher);
  EXPECT_EQ(resolved->command, "'" + appimage.string() + "' -f -g '/roms/Game.xci'");

  game.rom_folder = "folder-file-gone";
  const auto gone = proc::resolve_emulator_entry_launch(game);
  ASSERT_TRUE(gone.has_value());
  EXPECT_EQ(gone->install.kind, emulator_library::install_e::missing);

  // A command the player edited runs as written, whether or not the emulator is there.
  proc::ctx_t edited = game;
  edited.cmd = "gamemoderun eden -f -g '/roms/Game.xci'";
  EXPECT_FALSE(proc::resolve_emulator_entry_launch(edited).has_value());
  // One written for an emulator file that has since moved is still Polaris's to update.
  edited.cmd = "'/opt/Old/Eden.AppImage' -f -g '/roms/Game.xci'";
  EXPECT_TRUE(proc::resolve_emulator_entry_launch(edited).has_value());

  // Other entries are left exactly as saved.
  proc::ctx_t manual;
  manual.source = "manual";
  manual.emulator = "eden";
  manual.cmd = "eden";
  EXPECT_FALSE(proc::resolve_emulator_entry_launch(manual).has_value());
  proc::ctx_t custom = game;
  custom.emulator = "custom";
  EXPECT_FALSE(proc::resolve_emulator_entry_launch(custom).has_value());
}

TEST(ProcessEmulatorEntries, LaunchRefusesAMissingEmulatorBeforeSessionStateAndRunsTheResolvedCommand) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  const auto execute_start = source.find("int proc_t::execute_impl(");
  ASSERT_NE(execute_start, std::string::npos);
  const auto execute = source.substr(execute_start);

  const auto resolve = execute.find("resolve_emulator_entry_launch(app)");
  const auto refuse = execute.find("return launch_failure::refuse(503, \"emulator_not_installed\"", resolve);
  const auto validate = execute.find("validate_resolved_launch_profile_for_app(app, launch_session, client_profile)");
  const auto display_semantics = execute.find("apply_app_display_semantics(app, *launch_session)");
  const auto install_app = execute.find("    _app = app;\n");
  const auto apply_command = execute.find("_app.cmd = *resolved_emulator_command;", install_app);
  const auto effective_command = execute.find("std::string effective_cmd = _app.cmd;");
  ASSERT_NE(resolve, std::string::npos);
  ASSERT_NE(refuse, std::string::npos);
  ASSERT_NE(validate, std::string::npos);
  ASSERT_NE(display_semantics, std::string::npos);
  ASSERT_NE(install_app, std::string::npos);
  ASSERT_NE(apply_command, std::string::npos);
  ASSERT_NE(effective_command, std::string::npos);
  // No display, profile or generation state is touched for an emulator that cannot start.
  EXPECT_LT(refuse, validate);
  EXPECT_LT(refuse, display_semantics);
  EXPECT_LT(refuse, install_app);
  // The command the child actually runs comes from the resolved entry.
  EXPECT_LT(install_app, apply_command);
  EXPECT_LT(apply_command, effective_command);
}

#ifndef _WIN32
TEST(ProcessLaunchPreflight, NamesTheMissingProgramOrWorkingFolderAnEntryGivesOutright) {
  const std::set<std::string> on_disk {"/opt/game/bin/longshot", "/opt/game/bin", "/opt/My Game/game"};
  const auto exists = [&](const std::string &path) {
    return on_disk.contains(path);
  };
  // The entry from the report: env, one setting, then a program whose build folder was replaced (#723).
  const auto stale = proc::missing_launch_path(
    "env SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS=0 /srv/games/Longshot/nightly-128/bin/longshot",
    "/srv/games/Longshot/nightly-128/bin/longshot",
    exists
  );
  ASSERT_TRUE(stale);
  EXPECT_FALSE(stale->working_folder);
  EXPECT_EQ(stale->path, "/srv/games/Longshot/nightly-128/bin/longshot");

  // The working folder, when the program is there.
  const auto folder = proc::missing_launch_path("/opt/game/bin/longshot --fullscreen", "/opt/game/gone", exists);
  ASSERT_TRUE(folder);
  EXPECT_TRUE(folder->working_folder);
  EXPECT_EQ(folder->path, "/opt/game/gone");

  // A setting whose value is a path is still a setting, and a quoted path is one word.
  const auto valued = proc::missing_launch_path("env LD_LIBRARY_PATH=/opt/lib /gone/game", "", exists);
  ASSERT_TRUE(valued);
  EXPECT_EQ(valued->path, "/gone/game");
  const auto quoted = proc::missing_launch_path("'/opt/Old Game/game' --fullscreen", "", exists);
  ASSERT_TRUE(quoted);
  EXPECT_EQ(quoted->path, "/opt/Old Game/game");

  // What is there, and what only the launch can tell, is left to the launch as before.
  EXPECT_FALSE(proc::missing_launch_path("env A=1 /opt/game/bin/longshot", "/opt/game/bin", exists));
  EXPECT_FALSE(proc::missing_launch_path("'/opt/My Game/game'", "", exists));
  EXPECT_FALSE(proc::missing_launch_path("steam steam://rungameid/42", "", exists));
  EXPECT_FALSE(proc::missing_launch_path("flatpak run org.example.Game", "", exists));
  EXPECT_FALSE(proc::missing_launch_path("env -u DISPLAY /gone/game", "", exists));
  EXPECT_FALSE(proc::missing_launch_path("game", "", exists));
  EXPECT_FALSE(proc::missing_launch_path("", "", exists));
}

TEST(ProcessLaunchPreflight, EarlyExitReasonSaysHowTheProgramEnded) {
  EXPECT_EQ(proc::early_exit_reason(127 << 8, std::chrono::milliseconds {200}),
            "the app's program exited 0.2 s after it started, with code 127, which usually means the command it runs was not found");
  EXPECT_EQ(proc::early_exit_reason(126 << 8, std::chrono::milliseconds {1500}),
            "the app's program exited 1.5 s after it started, with code 126, which usually means the command it runs could not be run");
  EXPECT_EQ(proc::early_exit_reason(1 << 8, std::chrono::milliseconds {3400}), "the app's program exited 3.4 s after it started, with code 1");
  EXPECT_EQ(proc::early_exit_reason(9, std::chrono::milliseconds {1500}), "the app's program was ended 1.5 s after it started, by signal 9");
}
#endif

TEST(ProcessLaunchPreflight, LaunchRefusesAMissingProgramBeforeSessionStateWithTheCommandItWouldRun) {
  const auto source = read_source_file_for_contract("src/process.cpp");
  ASSERT_FALSE(source.empty());
  const auto execute_start = source.find("int proc_t::execute_impl(");
  ASSERT_NE(execute_start, std::string::npos);
  const auto execute = source.substr(execute_start);

  const auto emulator = execute.find("resolved_emulator_command = emulator_launch->command;");
  const auto check = execute.find("missing_launch_path(command, app.working_dir, on_disk)");
  const auto refuse = execute.find("\"app_program_missing\"", check);
  const auto validate = execute.find("validate_resolved_launch_profile_for_app(app, launch_session, client_profile)");
  const auto display_semantics = execute.find("apply_app_display_semantics(app, *launch_session)");
  const auto install_app = execute.find("    _app = app;\n");
  ASSERT_NE(emulator, std::string::npos);
  ASSERT_NE(check, std::string::npos);
  ASSERT_NE(refuse, std::string::npos);
  ASSERT_NE(validate, std::string::npos);
  ASSERT_NE(display_semantics, std::string::npos);
  ASSERT_NE(install_app, std::string::npos);
  // The command checked is the one the child would run: an emulator entry's is resolved first.
  EXPECT_LT(emulator, check);
  // No display, profile or generation state is touched for a program that is not there.
  EXPECT_LT(refuse, validate);
  EXPECT_LT(refuse, display_semantics);
  EXPECT_LT(refuse, install_app);
}
