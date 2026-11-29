/**
 * @file src/main.cpp
 * @brief Definitions for the main entry point for Sunshine.
 */
// standard includes
#ifdef __linux__
  #include "platform/linux/game_mode_host.h"
  #include "platform/linux/gamescope_process.h"
  #include "platform/linux/labwc_supervisor.h"

  #include <filesystem>
  #include <unistd.h>
#endif

#include <clocale>
#include <codecvt>
#include <csignal>
#include <exception>
#include <fstream>
#include <iostream>
#include <optional>

// local includes
#include "beat_times.h"
#include "client_profiles.h"
#include "confighttp.h"
#include "adaptive_bitrate.h"
#include "crash_report.h"
#include "display_device.h"
#include "entry_handler.h"
#include "globals.h"
#include "httpcommon.h"
#include "logging.h"
#include "main.h"
#include "nvhttp.h"
#include "process.h"
#include "stream_recorder.h"
#include "stream_stats.h"
#include "system_tray.h"
#include "upnp.h"
#include "uuid.h"
#include "video.h"

#ifdef _WIN32
  #include "platform/windows/misc.h"
  #include "platform/windows/virtual_display.h"
#elif __linux__
  #include "platform/linux/multiseat_moonlight_runtime.h"
  #include "platform/linux/multiseat_profile_catalog.h"
  #include "platform/linux/spaces_runtime.h"
  #include "platform/linux/spaces_runtime_move.h"
  #include "platform/linux/spaces_setup_service.h"
  #include "platform/linux/spaces_activation.h"
  #include "platform/linux/spaces_host_admin.h"
  #include "platform/linux/spaces_setup.h"
  #include "platform/linux/multiseat_container_host.h"
  #include "platform/linux/multiseat_launch_service.h"
  #include "rtsp.h"
  #include "platform/linux/session_manager.h"
  #include "platform/linux/stream_display_policy.h"
  #ifdef POLARIS_BUILD_PORTAL
    #include "platform/linux/kms_capture_readiness.h"
    #include "platform/linux/portal_capability.h"
  #endif
#endif

#define PROBE_DISPLAY_UUID "38F72B96-B00C-4F21-8B6C-E1BFF1602B0E"

#include <rs.h>

using namespace std::literals;

std::map<int, std::function<void()>> signal_handlers;

void on_signal_forwarder(int sig) {
  signal_handlers.at(sig)();
}

template<class FN>
void on_signal(int sig, FN &&fn) {
  signal_handlers.emplace(sig, std::forward<FN>(fn));

  std::signal(sig, on_signal_forwarder);
}

std::map<std::string_view, std::function<int(const char *name, int argc, char **argv)>> cmd_to_func {
  {"creds"sv, [](const char *name, int argc, char **argv) {
     return args::creds(name, argc, argv);
   }},
  {"help"sv, [](const char *name, int argc, char **argv) {
     return args::help(name);
   }},
  {"version"sv, [](const char *name, int argc, char **argv) {
     return args::version();
   }},
#ifdef __linux__
  {"spaces-runtime"sv, [](const char *name, int argc, char **argv) {
     return multiseat::spaces::runtime_command(argc, argv);
   }},
  {"multiseat-profiles"sv, [](const char *name, int argc, char **argv) {
     return multiseat::profiles::command(argc, argv);
   }},
  {"setup-host"sv, [](const char *name, int argc, char **argv) {
     return args::setup_host(name, argc, argv);
   }},
#endif
#ifdef _WIN32
  {"restore-nvprefs-undo"sv, [](const char *name, int argc, char **argv) {
     return args::restore_nvprefs_undo();
   }},
#endif
};

#ifdef __linux__
std::optional<int> dispatch_setup_host_before_user_state(int argc, char **argv) {
  for (int index = 1; index < argc; ++index) {
    const std::string_view argument {argv[index]};
    if (argument == "--help") {
      return std::nullopt;
    }
    if (argument.size() < 2 || argument[0] != '-' || argument[1] != '-') {
      if (!config::is_valid_command_prefix(argument)) {
        return std::nullopt;
      }
      continue;
    }
    if (argument != "--setup-host") {
      return std::nullopt;
    }

    // Host setup is a root-only machine operation. Dispatch it before config
    // parsing so sudo can never initialize the caller's per-user state as root.
    auto log_deinit_guard = logging::init(2, "");
    return args::setup_host(argv[0], argc - index - 1, argv + index + 1);
  }
  return std::nullopt;
}
#endif

#ifdef _WIN32
LRESULT CALLBACK SessionMonitorWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_ENDSESSION:
      {
        // Terminate ourselves with a blocking exit call
        std::cout << "Received WM_ENDSESSION"sv << std::endl;
        lifetime::exit_sunshine(0, false, "Windows session ending (WM_ENDSESSION)");
        return 0;
      }
    default:
      return DefWindowProc(hwnd, uMsg, wParam, lParam);
  }
}

WINAPI BOOL ConsoleCtrlHandler(DWORD type) {
  if (type == CTRL_CLOSE_EVENT) {
    BOOST_LOG(info) << "Console closed handler called";
    lifetime::exit_sunshine(0, false, "console window closed");
  }
  return FALSE;
}
#endif

#if defined POLARIS_TRAY && POLARIS_TRAY >= 1
constexpr bool tray_is_enabled = true;
#else
constexpr bool tray_is_enabled = false;
#endif

void mainThreadLoop(const std::shared_ptr<safe::event_t<bool>> &shutdown_event) {
  bool run_loop = false;

  // Conditions that would require the main thread event loop
#ifndef _WIN32
  run_loop = tray_is_enabled;  // On Windows, tray runs in separate thread, so no main loop needed for tray
#endif

  if (!run_loop) {
    BOOST_LOG(info) << "No main thread features enabled, skipping event loop"sv;
    return;
  }

  // Main thread event loop
  BOOST_LOG(info) << "Starting main loop"sv;
  while (true) {
    if (shutdown_event->peek()) {
      BOOST_LOG(info) << "Shutdown event detected, breaking main loop: "sv << lifetime::shutdown_reason();
      if (tray_is_enabled && config::sunshine.system_tray) {
        system_tray::end_tray();
      }
      break;
    }

    if (tray_is_enabled) {
      system_tray::process_tray_events();
    }

    // Sleep to avoid busy waiting
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

#include "library_catalog_host.h"
#ifdef __linux__
#include "library_catalog_local_games.h"
#endif

int main(int argc, char *argv[]) {
#ifdef __linux__
  if (argc == 3 && std::string_view(argv[1]) == "--catalog-local-game") return library_catalog::local_games::dispatch(argv[2]);
  if (argc == 3 && std::string_view(argv[1]) == "--catalog-eden") return library_catalog::run_saved_eden(argv[2]);
  if (const auto result = labwc_supervisor::dispatch(argc, argv)) return *result;
#endif

  // Polaris protocol and config decimals always use an ASCII full stop. Keep
  // that invariant even when a desktop toolkit initializes another locale.
  std::setlocale(LC_NUMERIC, "C");

  lifetime::argv = argv;

  task_pool_util::TaskPool::task_id_t force_shutdown = nullptr;

#ifdef _WIN32
  // Avoid searching the PATH in case a user has configured their system insecurely
  // by placing a user-writable directory in the system-wide PATH variable.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

  std::setlocale(LC_ALL, "C");
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  // Use UTF-8 conversion for the default C++ locale (used by boost::log).
  // Base this on the classic locale so startup does not depend on the host's
  // generated locale list being complete or valid.
  std::locale utf8_locale(std::locale::classic(), new std::codecvt_utf8<wchar_t>);
  std::locale::global(utf8_locale);
  try {
    boost::filesystem::path::imbue(utf8_locale);
  } catch (const std::exception &e) {
    // On POSIX, Boost.Filesystem returns the previous path locale from
    // std::locale(""). That can throw before logging is initialized when a
    // user's LANG/LC_* references an ungenerated locale. The new UTF-8 locale
    // has already been installed, so keep booting instead of aborting.
    std::cerr << "Warning: failed to read previous filesystem locale ("sv << e.what()
              << "); continuing with UTF-8 path handling."sv << std::endl;
  }
#pragma GCC diagnostic pop

#ifdef __linux__
  // Profile administration must not start a streaming host or initialize its
  // unrelated user configuration. Require the subcommand as the first argument.
  if (argc > 1 && std::string_view(argv[1]) == "--spaces-runtime") {
    auto log_deinit_guard = logging::init(2, "");
    return multiseat::spaces::runtime_command(argc - 2, argv + 2);
  }
  if (argc > 1 && std::string_view(argv[1]) == "--multiseat-profiles") {
    auto log_deinit_guard = logging::init(2, "");
    return multiseat::profiles::command(argc - 2, argv + 2);
  }
  if (const auto setup_host_result = dispatch_setup_host_before_user_state(argc, argv)) {
    return *setup_host_result;
  }
#endif

  // The version is answered before any configuration or per-user state is read: it prints two
  // lines, not the configuration, and it cannot disturb a Polaris that is serving.
  if (args::is_version_request(argc, argv)) {
    return args::version();
  }

  mail::man = std::make_shared<safe::mail_raw_t>();

  // parse config file
  if (config::parse(argc, argv)) {
    return 0;
  }

#if defined(__linux__) && defined(POLARIS_BUILD_PORTAL)
  // File capabilities are inherited by every thread, and capset() drops them
  // only for the thread that calls it. Drop what portal-oriented capture paths
  // and KWin screens cannot use while this is still the only thread: logging
  // starts one, and the drop makes the process dumpable, which would leave a
  // privileged thread in a process same-user programs may attach to.
  std::string capability_outcome;
  const auto capability_result = portal_capability::prepare_process_for_capture(
    config::video.capture,
    config::video.linux_display.stream_mode,
    config::video.linux_display.virtual_display_backend,
    &capability_outcome
  );
  // The same answer for the life of this process, whatever it held: a polaris-kms helper that runs
  // here without CAP_SYS_ADMIN gave it up for the portal or KWin on purpose. The console and the
  // Doctor read it, so neither calls that a helper without its capability.
  platf::kms_readiness::note_capability_set_aside(portal_capability::requires_unprivileged_process(
    config::video.capture,
    config::video.linux_display.stream_mode,
    config::video.linux_display.virtual_display_backend
  ));
#endif

  adaptive_bitrate::load_config();

  cursor::set_visible(config::input.mouse_cursor_visible);

  auto log_deinit_guard = logging::init(config::sunshine.min_log_level, config::sunshine.log_file);
  if (!log_deinit_guard) {
    BOOST_LOG(error) << "Logging failed to initialize"sv;
  }

  // logging can begin at this point
  // if anything is logged prior to this point, it will appear in stdout, but not in the log viewer in the UI
  // the version should be printed to the log before anything else
  BOOST_LOG(info) << PROJECT_NAME << " version: " << PROJECT_VERSION << " commit: " << PROJECT_VERSION_COMMIT;

  if (config::created_default_library) {
    try {
      library_catalog::host()->initialize_fresh_library();
    } catch (const std::exception &e) {
      BOOST_LOG(warning) << "Could not initialize included Library plugins: " << e.what();
    }
  }

  // Classify how the previous run ended and record that this one is live, then
  // arm the handlers that leave evidence if it is not. This has to happen after
  // logging is up, so the verdict on the previous run reaches the log, and
  // before anything that can fault. Only the process that serves does it: a
  // command that exits, or a second Polaris beside the one that owns the
  // runtime log, is not the run the record is about.
  const auto run_role = crash_report::classify_run_role(
    !config::sunshine.cmd.name.empty(),
    logging::runtime_log_owned_elsewhere()
  );
  crash_report::begin_run(platf::appdata(), config::sunshine.log_file, PROJECT_VERSION, run_role);
  crash_report::install_fatal_handlers();

#ifdef __linux__
  #ifdef POLARIS_BUILD_CUDA
  constexpr auto linux_cuda_build_feature = "enabled"sv;
  #else
  constexpr auto linux_cuda_build_feature = "disabled"sv;
  #endif
  #ifdef POLARIS_BUILD_VULKAN
  constexpr auto linux_vulkan_build_feature = "enabled"sv;
  #else
  constexpr auto linux_vulkan_build_feature = "disabled"sv;
  #endif
  BOOST_LOG(info) << "Build features: cuda="sv << linux_cuda_build_feature
                  << " vulkan="sv << linux_vulkan_build_feature;
#endif

  // Log publisher metadata
  log_publisher_data();

  // Log modified_config_settings (mask sensitive values)
  for (auto &[name, val] : config::modified_config_settings) {
    BOOST_LOG(info) << "config: '"sv << name << "' = "sv << config::redact_config_value(name, val);
  }
  config::modified_config_settings.clear();

#ifdef __linux__
  // The load ran inside config::parse, before logging was up. What it did to the capture setting
  // waited for this point, so it lands in polaris.log right after the config lines it explains.
  stream_display_policy::log_config_load_notes();
#endif

#if defined(__linux__) && defined(POLARIS_BUILD_PORTAL)
  if (!capability_outcome.empty()) {
    if (capability_result == portal_capability::prepare_result_e::failed) {
      BOOST_LOG(error) << "portal: "sv << capability_outcome;
    } else {
      BOOST_LOG(info) << "portal: "sv << capability_outcome;
    }
  }
#endif

  // Initialize stream recorder from config
  stream_recorder::load_config();

  // P0-5 benchmark run-capture's control plane (measurement-spec-v1.md 6.4)
  // is disabled by default; this is the one-time, startup-only read of
  // that gate. Every engine precondition and the control-surface auth
  // gate check stream_stats::benchmark_control_plane_enabled() themselves,
  // not config::sunshine.benchmark_mode_enabled directly, so this is the
  // only place the two are ever connected.
  stream_stats::set_benchmark_control_plane_enabled(config::sunshine.benchmark_mode_enabled);

  if (!config::sunshine.cmd.name.empty()) {
    auto fn = cmd_to_func.find(config::sunshine.cmd.name);
    if (fn == std::end(cmd_to_func)) {
      BOOST_LOG(fatal) << "Unknown command: "sv << config::sunshine.cmd.name;

      BOOST_LOG(info) << "Possible commands:"sv;
      for (auto &[key, _] : cmd_to_func) {
        BOOST_LOG(info) << '\t' << key;
      }

      return 7;
    }

    return fn->second(argv[0], config::sunshine.cmd.argc, config::sunshine.cmd.argv);
  }

#ifdef __linux__
  // Repair manual/SSH launches from the user manager before display, tray, or preview paths touch Wayland.
  session_manager::repair_desktop_session_environment();
#endif

  // Adding guard here first as it also performs recovery after crash,
  // otherwise people could theoretically end up without display output.
  // It also should be destroyed before forced shutdown to expedite the cleanup.
  auto display_device_deinit_guard = display_device::init(platf::appdata() / "display_device.state", config::video);
  if (!display_device_deinit_guard) {
    BOOST_LOG(error) << "Display device session failed to initialize"sv;
  }

  // Load per-client display profiles (from <appdata>/client_profiles.json)
  client_profiles::load();

#ifdef _WIN32
  // Modify relevant NVIDIA control panel settings if the system has corresponding gpu
  if (nvprefs_instance.load()) {
    // Restore global settings to the undo file left by improper termination of sunshine.exe
    nvprefs_instance.restore_from_and_delete_undo_file_if_exists();
    // Modify application settings for sunshine.exe
    nvprefs_instance.modify_application_profile();
    // Modify global settings, undo file is produced in the process to restore after improper termination
    nvprefs_instance.modify_global_profile();
    // Unload dynamic library to survive driver re-installation
    nvprefs_instance.unload();
  }

  // Wait as long as possible to terminate Sunshine.exe during logoff/shutdown
  SetProcessShutdownParameters(0x100, SHUTDOWN_NORETRY);

  // We must create a hidden window to receive shutdown notifications since we load gdi32.dll
  std::promise<HWND> session_monitor_hwnd_promise;
  auto session_monitor_hwnd_future = session_monitor_hwnd_promise.get_future();
  std::promise<void> session_monitor_join_thread_promise;
  auto session_monitor_join_thread_future = session_monitor_join_thread_promise.get_future();

  std::thread session_monitor_thread([&]() {
    session_monitor_join_thread_promise.set_value_at_thread_exit();

    WNDCLASSA wnd_class {};
    wnd_class.lpszClassName = "SunshineSessionMonitorClass";
    wnd_class.lpfnWndProc = SessionMonitorWindowProc;
    if (!RegisterClassA(&wnd_class)) {
      session_monitor_hwnd_promise.set_value(nullptr);
      BOOST_LOG(error) << "Failed to register session monitor window class"sv << std::endl;
      return;
    }

    auto wnd = CreateWindowExA(
      0,
      wnd_class.lpszClassName,
      "Sunshine Session Monitor Window",
      0,
      CW_USEDEFAULT,
      CW_USEDEFAULT,
      CW_USEDEFAULT,
      CW_USEDEFAULT,
      nullptr,
      nullptr,
      nullptr,
      nullptr
    );

    session_monitor_hwnd_promise.set_value(wnd);

    if (!wnd) {
      BOOST_LOG(error) << "Failed to create session monitor window"sv << std::endl;
      return;
    }

    ShowWindow(wnd, SW_HIDE);

    // Run the message loop for our window
    MSG msg {};
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessage(&msg);
    }
  });

  auto session_monitor_join_thread_guard = util::fail_guard([&]() {
    if (session_monitor_hwnd_future.wait_for(1s) == std::future_status::ready) {
      if (HWND session_monitor_hwnd = session_monitor_hwnd_future.get()) {
        PostMessage(session_monitor_hwnd, WM_CLOSE, 0, 0);
      }

      if (session_monitor_join_thread_future.wait_for(1s) == std::future_status::ready) {
        session_monitor_thread.join();
        return;
      } else {
        BOOST_LOG(warning) << "session_monitor_join_thread_future reached timeout";
      }
    } else {
      BOOST_LOG(warning) << "session_monitor_hwnd_future reached timeout";
    }

    session_monitor_thread.detach();
  });

#endif

  task_pool.start(1);

  // Create signal handler after logging has been initialized
  // Where the dataset lives and whether lookups are permitted are both this layer's
  // to know; the module itself takes them as arguments so it stays linkable on its own.
  beat_times::configure(platf::appdata() / "beat_times.json", config::sunshine.beat_times_lookup);

  // The beat-times worker holds a joinable thread; it has to be stopped before the
  // statics it touches are torn down.
  auto beat_times_guard = util::fail_guard([]() {
    beat_times::shutdown();
  });

  auto shutdown_event = mail::man->event<bool>(mail::shutdown);
  on_signal(SIGINT, [&force_shutdown, &display_device_deinit_guard, shutdown_event]() {
    // A SIGINT that did not come from exit_sunshine() has no recorded reason
    // yet; first reason wins, so this only fills in the external case.
    lifetime::note_shutdown_reason("SIGINT received");
    BOOST_LOG(info) << "Shutdown handler called: "sv << lifetime::shutdown_reason();

    auto task = []() {
      BOOST_LOG(fatal) << "10 seconds passed, yet Polaris is still running: Forcing shutdown"sv;
      logging::log_flush();
      lifetime::debug_trap();
    };

    // #204: before the teardown below can end a session, so no restore to Game Mode starts while
    // Polaris stops, and any transition or restore in flight ends at its next check. Lock-free.
    prelaunch::request_stop();
    proc::proc.terminate();

    force_shutdown = task_pool.pushDelayed(task, 10s).task_id;

    shutdown_event->raise(true);
    display_device_deinit_guard = nullptr;
  });

  on_signal(SIGTERM, [&force_shutdown, &display_device_deinit_guard, shutdown_event]() {
    lifetime::note_shutdown_reason("SIGTERM received");
    BOOST_LOG(info) << "Terminate handler called: "sv << lifetime::shutdown_reason();
    // Whoever sent SIGTERM (systemctl stop or restart, a session ending) wants
    // this process gone. A restart requested earlier must not re-exec in its place.
    lifetime::set_restart_in_place_pending(false);
    prelaunch::request_stop();

    auto task = []() {
      BOOST_LOG(fatal) << "10 seconds passed, yet Polaris is still running: Forcing shutdown"sv;
      logging::log_flush();
      lifetime::debug_trap();
    };
    force_shutdown = task_pool.pushDelayed(task, 10s).task_id;

    shutdown_event->raise(true);
    display_device_deinit_guard = nullptr;
  });

  // Restart and quit requests from the console and the tray begin the same
  // shutdown as SIGINT, on the requesting thread and without a signal that a
  // concurrent std::system() call could swallow.
  lifetime::set_shutdown_request_handler([]() {
    signal_handlers.at(SIGINT)();
  });

#ifdef _WIN32
  // Terminate gracefully on Windows when console window is closed
  SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
#endif

  proc::refresh(config::stream.file_apps);

  // If any of the following fail, we log an error and continue event though sunshine will not function correctly.
  // This allows access to the UI to fix configuration problems or view the logs.

  auto platf_deinit_guard = platf::init();
  if (!platf_deinit_guard) {
    BOOST_LOG(error) << "Platform failed to initialize"sv;
  }

  auto proc_deinit_guard = proc::init();
  if (!proc_deinit_guard) {
    BOOST_LOG(error) << "Proc failed to initialize"sv;
  }

  // nanors dispatches per codec. Its table initializer is intentionally not
  // synchronized, so warm it before any audio/video stream can create a codec.
  auto fec_warmup = reed_solomon_new(1, 1);
  if (!fec_warmup) {
    BOOST_LOG(fatal) << "Unable to initialize FEC encoder"sv;
    return crash_report::note_failed_start(1, "start failed: FEC encoder could not be initialized");
  }
  reed_solomon_release(fec_warmup);
  auto input_deinit_guard = input::init();

#ifdef __linux__
  std::shared_ptr<multiseat::profile_launch_service_t> profile_service;
  auto spaces_setup = multiseat::spaces::make_setup_service(platf::appdata(),
    !config::multiseat.enabled && config::multiseat.config_file.empty() && !config::input.multiseat_moonlight_input);
  auto spaces_setup_guard = util::fail_guard([&] {
    spaces_setup->shutdown();
    multiseat::spaces::uninstall_setup_service(spaces_setup);
  });
  if (!multiseat::spaces::install_setup_service(spaces_setup)) {
    return crash_report::note_failed_start(1, "start failed: Spaces setup service could not be installed");
  }
  // Host setup from the Spaces page. Every probe reads the installed services, so the order in
  // which they stop at exit does not matter.
  auto host_admin = multiseat::spaces::make_host_admin_service({
    .setup_active = [] {
      const auto setup = multiseat::spaces::installed_setup_service();
      const auto job = setup ? setup->snapshot().value("job", nlohmann::json {}) : nlohmann::json {};
      const auto state = job.is_object() ? job.value("state", std::string {}) : std::string {};
      return state == "downloading" || state == "preparing" || state == "configuring";
    },
    .spaces_active = [] {
      // A Space moving to another runtime is downloading it or changing the catalog.
      if (const auto mover = multiseat::spaces::installed_move_service(); mover && mover->active()) return true;
      const auto service = multiseat::installed_profile_service();
      if (!service) return false;
      const auto admin = service->admin_snapshot();
      return admin.changing || !admin.activity.empty();
    },
    .stream_active = [] {
      // Include the admitted launch waiting for RTSP, even for a desktop with no owned app.
      return rtsp_stream::session_count() != 0 || rtsp_stream::session_snapshot({}).pending_sessions != 0;
    },
    .setup = []() -> std::optional<nlohmann::json> {
      multiseat::container::local_host_t host;
      const auto service = multiseat::installed_profile_service();
      return multiseat::spaces::inspect_setup(host, config::multiseat.enabled, service && service->admin_snapshot().available);
    },
    .resumable_active = [] { return proc::proc.running() > 0; },
    .session_active = [] { return confighttp::get_session_state() != "idle"; },
  });
  auto host_admin_guard = util::fail_guard([&] {
    host_admin->shutdown();
    multiseat::spaces::uninstall_host_admin_service(host_admin);
  });
  if (!multiseat::spaces::install_host_admin_service(host_admin)) {
    return crash_report::note_failed_start(1, "start failed: Spaces host setup service could not be installed");
  }
  auto profile_service_guard = util::fail_guard([&] {
    if (profile_service) {
      profile_service->stop_admission();
      multiseat::uninstall_profile_launch_service(profile_service);
    }
  });
  // Declared after the profile service so it stops first: a move hands its catalog change to it.
  std::shared_ptr<multiseat::spaces::move_service_t> runtime_move;
  auto runtime_move_guard = util::fail_guard([&] {
    if (runtime_move) {
      runtime_move->shutdown();
      multiseat::spaces::uninstall_move_service(runtime_move);
    }
  });
  if (config::multiseat.enabled) {
    const auto managed_paths = multiseat::spaces::activation_paths(platf::appdata(), config::sunshine.config_file);
    const bool managed = config::multiseat.config_file == managed_paths.controller;
    std::optional<multiseat::production_controller_options_t> options;
    if (managed) {
      // Guided setup's controller: its GPU is found again by PCI address, since DRM numbers move across boots.
      multiseat::container::local_host_t host;
      auto loaded = multiseat::spaces::load_managed_controller(managed_paths, host);
      for (const auto &[saved, current] : loaded.moved) {
        BOOST_LOG(info) << "Spaces graphics node "sv << saved.string() << " is "sv << current.string()
                        << " after this boot; using it for this run"sv;
      }
      if (!loaded.options) {
        BOOST_LOG(error) << "Spaces are off for this run: "sv << loaded.problem;
      } else if (!multiseat::spaces::prepare_managed_ipc(managed_paths)) {
        BOOST_LOG(error) << "Spaces are off for this run: their private directory "sv << managed_paths.ipc.string()
                         << " could not be prepared"sv;
      } else {
        options = std::move(loaded.options);
      }
    } else {
      options = multiseat::load_controller_options(config::multiseat.config_file);
      if (!options) BOOST_LOG(error) << "Multiseat configuration "sv << config::multiseat.config_file << " is invalid"sv;
    }
    if (config::input.multiseat_moonlight_input) {
      BOOST_LOG(error) << "Multiseat cannot start while multiseat_moonlight_input, the separate input owner, is on"sv;
    }
    if ((!options || config::input.multiseat_moonlight_input) && !managed) {
      return crash_report::note_failed_start(1, "start failed: multiseat configuration is invalid or its input owner conflicts");
    }
    if (options && !config::input.multiseat_moonlight_input) {
      auto created = multiseat::create_production_controller_runtime(*options);
      if (created.status == multiseat::controller_runtime_create_status_e::ready_enabled && created.runtime) {
        profile_service = std::make_shared<multiseat::profile_launch_service_t>(
          multiseat::make_profile_controller(std::move(created.runtime)), std::chrono::seconds(25),
          multiseat::profile_admin_options_t {
            .catalog = options->profile_catalog,
            .reload = [settings = *options]() -> std::unique_ptr<multiseat::profile_controller_t> {
              auto replacement = multiseat::create_production_controller_runtime(settings);
              if (replacement.status != multiseat::controller_runtime_create_status_e::ready_enabled) {
                BOOST_LOG(error) << "Spaces controller could not be rebuilt after a change (status "sv
                                 << static_cast<int>(replacement.status) << ')';
                return nullptr;
              }
              return multiseat::make_profile_controller(std::move(replacement.runtime));
            }
          });
        if (!multiseat::install_profile_launch_service(profile_service)) {
          return crash_report::note_failed_start(1, "start failed: multiseat profile service could not be installed");
        }
        runtime_move = multiseat::spaces::make_move_service();
        if (!multiseat::spaces::install_move_service(runtime_move)) {
          return crash_report::note_failed_start(1, "start failed: Spaces move service could not be installed");
        }
        BOOST_LOG(info) << "Multiseat profile controller started"sv;
      } else if (created.status != multiseat::controller_runtime_create_status_e::ready_disabled) {
        BOOST_LOG(error) << "Multiseat controller could not establish its configured authority"sv;
        if (!managed) {
          return crash_report::note_failed_start(1, "start failed: multiseat controller could not establish its authority");
        }
      }
    }
  }
  auto multiseat_runtime_created =
    multiseat::input::create_production_moonlight_session_runtime({
      .enabled = config::input.multiseat_moonlight_input,
    });
  auto multiseat_runtime = std::move(multiseat_runtime_created.runtime);
  switch (multiseat_runtime_created.status) {
    case multiseat::input::moonlight_runtime_create_status_e::ready_disabled:
      break;
    case multiseat::input::moonlight_runtime_create_status_e::ready_enabled:
      BOOST_LOG(warning)
        << "Experimental Moonlight multiseat input owner is enabled; "sv
        << "only previously admitted authenticated launch selections can use it"sv;
      break;
    case multiseat::input::moonlight_runtime_create_status_e::invalid_factory:
    case multiseat::input::moonlight_runtime_create_status_e::backend_unavailable:
    case multiseat::input::moonlight_runtime_create_status_e::activation_install_rejected:
    case multiseat::input::moonlight_runtime_create_status_e::runtime_install_rejected:
      BOOST_LOG(error)
        << "Moonlight multiseat input owner was unavailable (status "sv
        << static_cast<int>(multiseat_runtime_created.status)
        << "); ordinary unselected streaming remains active"sv;
      break;
  }
#endif

  if (input::probe_gamepads()) {
    BOOST_LOG(warning) << "No gamepad input is available"sv;
  }

  bool defer_encoder_probe_until_cage = false;
#ifdef __linux__
  defer_encoder_probe_until_cage = stream_display_policy::resolve(stream_display_policy::input_t {}).should_defer_encoder_probe;
#endif

  if (defer_encoder_probe_until_cage) {
    BOOST_LOG(info) << "Linux cage compositor is enabled; deferring encoder probe until the session-time cage runtime is available"sv;
  } else if (video::probe_encoders()) {
#ifdef _WIN32
    bool allow_probing = video::allow_encoder_probing();
    // Create a temporary virtual display for encoder capability probing
    if (proc::vDisplayDriverStatus == VDISPLAY::DRIVER_STATUS::OK) {
      std::string probe_uuid_str = PROBE_DISPLAY_UUID;
      auto probe_uuid = uuid_util::uuid_t::parse(probe_uuid_str);
      auto* probe_guid = (GUID*)(void*)&probe_uuid;

      BOOST_LOG(info) << "Creating a temporary virtual display to probe for encoders..."sv;

      if (!config::video.adapter_name.empty()) {
        VDISPLAY::setRenderAdapterByName(platf::from_utf8(config::video.adapter_name));
      }

      VDISPLAY::createVirtualDisplay(
        probe_uuid_str.c_str(),
        "Probe",
        800,
        600,
        60,
        *probe_guid
      );

      std::this_thread::sleep_for(500ms);

      // Probe again anyways
      if (video::probe_encoders()) {
        if (allow_probing) {
          BOOST_LOG(error) << "Video failed to find working encoder: allow probing but failed"sv;
        } else {
          BOOST_LOG(error) << "Video failed to find working encoder even after attempted with a virtual display"sv;
        }
      }

      VDISPLAY::removeVirtualDisplay(*probe_guid);
    } else if (!allow_probing) {
      BOOST_LOG(error) << "Video failed to find working encoder: probe failed and virtual display driver isn't initialized"sv;
    }
#else
    BOOST_LOG(error) << "Video failed to find working encoder: probing failed."sv;
#endif
  }

  if (http::init()) {
    BOOST_LOG(fatal) << "HTTP interface failed to initialize"sv;

#ifdef _WIN32
    BOOST_LOG(fatal) << "To relaunch Apollo successfully, use the shortcut in the Start Menu. Do not run sunshine.exe manually."sv;
    std::this_thread::sleep_for(10s);
#endif

    return crash_report::note_failed_start(-1, "start failed: HTTP interface failed to initialize");
  }

  std::unique_ptr<platf::deinit_t> mDNS;
  auto sync_mDNS = std::async(std::launch::async, [&mDNS]() {
    if (config::sunshine.enable_discovery) {
      mDNS = platf::publish::start();
    }
  });

  std::unique_ptr<platf::deinit_t> upnp_unmap;
  auto sync_upnp = std::async(std::launch::async, [&upnp_unmap]() {
    upnp_unmap = upnp::start();
  });

  // FIXME: Temporary workaround: Simple-Web_server needs to be updated or replaced
  if (shutdown_event->peek()) {
    return lifetime::desired_exit_code;
  }

  std::thread httpThread {nvhttp::start};
  std::thread configThread {confighttp::start};
  std::thread rtspThread {rtsp_stream::start};

#ifdef _WIN32
  // If we're using the default port and GameStream is enabled, warn the user
  if (config::sunshine.port == 47989 && is_gamestream_enabled()) {
    BOOST_LOG(fatal) << "GameStream is still enabled in GeForce Experience! This *will* cause streaming problems with Apollo!"sv;
    BOOST_LOG(fatal) << "Disable GameStream on the SHIELD tab in GeForce Experience or change the Port setting on the Advanced tab in the Apollo Web UI."sv;
  }
#endif

  bool start_tray = tray_is_enabled && config::sunshine.system_tray;
#ifdef __linux__
  if (start_tray && platf::game_mode_host::suppress_tray_for_headless_boot()) {
    BOOST_LOG(info) << "Not starting the system tray: the headless-boot service must outlive the desktop compositor"sv;
    start_tray = false;
  }
  if (start_tray) {
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    const auto runtime_dir = (runtime && *runtime) ? std::filesystem::path(runtime) :
                                                     std::filesystem::path("/run/user") / std::to_string(getuid());
    const char *display = std::getenv("DISPLAY");
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    const bool gamescope_mode = config::video.linux_display.stream_mode == "gamescope_stream" ||
                                config::video.linux_display.private_runtime == "gamescope";
    if (const auto reason = stream_runtime::gamescope_process::display_polaris_restarts(
          display ? display : "", desktop ? desktop : "", gamescope_mode, runtime_dir / "polaris-gamescope.pid"
        )) {
      BOOST_LOG(info) << "Not starting the system tray: "sv << *reason
                      << ", and Polaris restarts that gamescope during streams, which would end the tray and Polaris with it"sv;
      start_tray = false;
    }
  }
#endif
  if (start_tray) {
    BOOST_LOG(info) << "Starting system tray"sv;
#ifdef _WIN32
    // TODO: Windows has a weird bug where when running as a service and on the first Windows boot,
    // he tray icon would not appear even though Sunshine is running correctly otherwise.
    // Restarting the service would allow the icon to appear normally.
    // For now we will keep the Windows tray icon on a separate thread.
    // Ideally, we would run the system tray on the main thread for all platforms.
    system_tray::init_tray_threaded();
#else
    system_tray::init_tray();
#endif
  }

  mainThreadLoop(shutdown_event);

  // Wait for shutdown, this is not necessary when we're using the main event loop
  shutdown_event->view();
  // #204: joins a restore worker that is still settling, outside every lock (it was told to stop).
  prelaunch::shutdown();

#ifdef __linux__
  if (profile_service) profile_service->stop_admission();
  spaces_setup->shutdown();
#endif

  httpThread.join();
  configThread.join();
  rtspThread.join();

  // Packet producers have stopped. Drain the recorder worker before its dependencies.
  stream_recorder::shutdown();

#ifdef __linux__
  if (profile_service && !profile_service->shutdown(5s)) {
    BOOST_LOG(error) << "Multiseat cleanup remains incomplete; retaining fenced authority until process exit"sv;
  }
  multiseat::uninstall_profile_launch_service(profile_service);
  profile_service.reset();
  if (multiseat_runtime) {
    const auto report = multiseat_runtime->shutdown();
    if (report.status !=
          multiseat::input::moonlight_coordinator_shutdown_status_e::closed &&
        report.status !=
          multiseat::input::moonlight_coordinator_shutdown_status_e::already_closed) {
      BOOST_LOG(error)
        << "Moonlight multiseat input cleanup remained incomplete; "sv
        << "retaining its closed owner until process exit (failures="sv
        << report.cleanup_failures << ')';
      // Destruction cannot safely release dependencies after an indeterminate
      // input teardown. The process is already exiting, so retain the closed
      // owner and let the kernel reclaim it without reopening singleton input.
      (void) multiseat_runtime.release();
    }
  }
#endif

  task_pool.stop();
  task_pool.join();

#ifdef _WIN32
  // Restore global NVIDIA control panel settings
  if (nvprefs_instance.owning_undo_file() && nvprefs_instance.load()) {
    nvprefs_instance.restore_global_profile();
    nvprefs_instance.unload();
  }

  // Stop the threaded tray if it was started
  if (tray_is_enabled && config::sunshine.system_tray) {
    system_tray::end_tray_threaded();
  }
#endif

  // Reached only by ordinary control flow, which is exactly what makes it
  // meaningful: a run killed before this point is recorded as unclean.
  crash_report::note_clean_exit(lifetime::desired_exit_code, lifetime::shutdown_reason());

  return lifetime::desired_exit_code;
}
