cmake_minimum_required(VERSION 3.13)
# https://github.com/google/oss-policies-info/blob/main/foundational-cxx-support-matrix.md#foundational-c-support

project(test_polaris)

include_directories("${CMAKE_SOURCE_DIR}")

enable_testing()
option(BUILD_FULL_TESTS "Build the full Polaris test suite" OFF)
# Report-only recorder cost probe (#357, docs/recorder_cost.md): off unless asked for, and only
# where it can run, so an explicit request elsewhere fails instead of building nothing.
option(POLARIS_ENABLE_RECORDER_COST_PROBE "Build the report-only recorder cost probe (Linux, full tests)" OFF)
if(POLARIS_ENABLE_RECORDER_COST_PROBE AND NOT (BUILD_FULL_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "POLARIS_ENABLE_RECORDER_COST_PROBE requires Linux and BUILD_FULL_TESTS=ON")
endif()

# Add GoogleTest directory to the project
set(GTEST_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third-party/googletest")
set(INSTALL_GTEST OFF)
set(INSTALL_GMOCK OFF)
add_subdirectory("${GTEST_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/googletest")
include_directories("${GTEST_SOURCE_DIR}/googletest/include" "${GTEST_SOURCE_DIR}")

# coverage
# https://gcovr.com/en/stable/guide/compiling.html#compiler-options
if(BUILD_TEST_COVERAGE)
    set(CMAKE_CXX_FLAGS "-fprofile-arcs -ftest-coverage -ggdb -O0")
    set(CMAKE_C_FLAGS "-fprofile-arcs -ftest-coverage -ggdb -O0")
endif()

# if windows
if (WIN32)
    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)  # cmake-lint: disable=C0103
endif ()

# modify POLARIS_DEFINITIONS for test-only paths
if (WIN32)
    list(APPEND
            POLARIS_DEFINITIONS POLARIS_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/windows/assets/shaders/directx")
elseif (NOT APPLE)
    list(APPEND POLARIS_DEFINITIONS POLARIS_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/linux/assets/shaders/opengl")
endif ()

set(TEST_DEFINITIONS)  # list will be appended as needed

# this indicates we're building tests in case Polaris needs to adjust some code or add private tests
list(APPEND TEST_DEFINITIONS POLARIS_TESTS)
list(APPEND TEST_DEFINITIONS POLARIS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
list(APPEND TEST_DEFINITIONS POLARIS_TEST_BIN_DIR="${CMAKE_CURRENT_BINARY_DIR}")

if(NOT WIN32)
    find_package(Udev 255)  # we need 255+ for udevadm verify
    message(STATUS "UDEV_FOUND: ${UDEV_FOUND}")
    if(UDEV_FOUND)
        list(APPEND TEST_DEFINITIONS UDEVADM_EXECUTABLE="${UDEVADM_EXECUTABLE}")
    endif()
endif()

set(POLARIS_SOURCES
        ${POLARIS_TARGET_FILES})

# remove main.cpp from the list of sources
list(REMOVE_ITEM POLARIS_SOURCES ${CMAKE_SOURCE_DIR}/src/main.cpp)

set(TEST_MAIN_SOURCE
    ${CMAKE_SOURCE_DIR}/tests/tests_main.cpp
)

set(TEST_SUPPORT_SOURCES
    ${CMAKE_SOURCE_DIR}/src/bounded_log_file.cpp
    ${CMAKE_SOURCE_DIR}/src/vrr_trace.cpp
    ${CMAKE_SOURCE_DIR}/src/confighttp_validation.cpp
    ${CMAKE_SOURCE_DIR}/src/confighttp_benchmark_auth.cpp
    ${CMAKE_SOURCE_DIR}/src/browser_stream_protocol.cpp
    ${CMAKE_SOURCE_DIR}/src/crash_report.cpp
    ${CMAKE_SOURCE_DIR}/src/client_support_report.cpp
    ${CMAKE_SOURCE_DIR}/src/config_file_update.cpp
    ${CMAKE_SOURCE_DIR}/src/doctor_v2.cpp
    ${CMAKE_SOURCE_DIR}/src/doctor_trial.cpp
    ${CMAKE_SOURCE_DIR}/src/file_handler.cpp
    ${CMAKE_SOURCE_DIR}/src/log_tail_api.cpp
    ${CMAKE_SOURCE_DIR}/src/private_state_file.cpp
    ${CMAKE_SOURCE_DIR}/src/recovery_profile.cpp
    ${CMAKE_SOURCE_DIR}/src/stream_fec.cpp
    ${CMAKE_SOURCE_DIR}/tests/fixtures/nanors_cpu_dispatch.c
    ${CMAKE_SOURCE_DIR}/tests/fixtures/rtsp_option_ownership.c
    ${CMAKE_SOURCE_DIR}/src/rtsp_content_length.cpp
    ${CMAKE_SOURCE_DIR}/src/rtsp_handler_parsing.cpp
    ${CMAKE_SOURCE_DIR}/src/control_messages.cpp
    ${CMAKE_SOURCE_DIR}/src/web_session_store.cpp
    ${CMAKE_SOURCE_DIR}/src/beat_times.cpp
    ${CMAKE_SOURCE_DIR}/src/display_planner.cpp
    ${CMAKE_SOURCE_DIR}/src/game_library_scanner.cpp
    ${CMAKE_SOURCE_DIR}/src/epic_library.cpp
    ${CMAKE_SOURCE_DIR}/src/globals.cpp
    ${CMAKE_SOURCE_DIR}/src/logging.cpp
    ${CMAKE_SOURCE_DIR}/src/update_status.cpp
    ${CMAKE_SOURCE_DIR}/src/verified_action.cpp
    ${CMAKE_SOURCE_DIR}/third-party/nanors/rs.c
    ${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl/oblas_common.c
    ${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl/oblas_lite.c
)

if(NOT WIN32 AND NOT APPLE AND NOT POLARIS_HAVE_LIBVA_MAP_BUFFER2)
    list(APPEND TEST_SUPPORT_SOURCES
        ${CMAKE_SOURCE_DIR}/src/platform/linux/libva_compat.cpp
    )
endif()

if(NOT WIN32)
    list(APPEND TEST_SUPPORT_SOURCES
        ${CMAKE_SOURCE_DIR}/src/platform/linux/gamescope_process.cpp
    )
endif()

# VrrClockProofTests (fast) parses /proc/<pid>/stat through the Linux probe's parse_starttime.
# The shared test main also dispatches the labwc supervisor, which hands off the compositor identity
# through the channel (itself using parse_starttime). Targets built on test_polaris_runtime_objects
# already get both from the production list; only the standalone targets need them here.
if(UNIX AND NOT APPLE)
    set(TEST_LINUX_SUPERVISOR_SOURCES
        ${CMAKE_SOURCE_DIR}/src/platform/linux/vrr_clock_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/compositor_identity_channel.cpp
    )
    list(APPEND TEST_SUPPORT_SOURCES ${TEST_LINUX_SUPERVISOR_SOURCES})
endif()

set(TEST_AUDIT_SUPPORT_SOURCES
    ${CMAKE_SOURCE_DIR}/src/confighttp_validation.cpp
    ${CMAKE_SOURCE_DIR}/src/bounded_log_file.cpp
    ${CMAKE_SOURCE_DIR}/src/file_handler.cpp
    ${CMAKE_SOURCE_DIR}/src/globals.cpp
    ${CMAKE_SOURCE_DIR}/src/logging.cpp
)
if(UNIX AND NOT APPLE)
    list(APPEND TEST_AUDIT_SUPPORT_SOURCES ${TEST_LINUX_SUPERVISOR_SOURCES})
endif()

set(TEST_FAST_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_rtsp_option_ownership.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_rtsp_content_length.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_rtsp_handler_parsing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_control_messages.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_lookup_workers.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_lookup_worker_admission.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_packet_owner.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_bounded_log_file.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_benchmark_control_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_confighttp_validation.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_confighttp_benchmark_auth.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_download_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_client_settings_advertisement.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_config_file_update.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_browser_stream_protocol.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_crash_report.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_client_support_report.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cursor_visibility.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_file_handler.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_host_setup_facts.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_log_tail_api.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_private_state_file.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recovery_profile.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_verified_action.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_web_session_store.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_beat_times.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_display_planner.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_library_scanner.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_epic_library.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kmsgrab_logging_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kms_capture_metadata.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pyrowave_availability.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_codec_support_readout.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_hdr_probe_guard_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_preallocated_gamepad_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_capture_backend_fallback_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_egl_ctx_release_guard_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_labwc_render_device_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_linux_platform_hardening_source.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_logging.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_linux_stream_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_prepared_ffmpeg.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pulse_mainloop_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_reed_solomon.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_session_media_gate.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_source_safety_contracts.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_fec.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_frame_feedback.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_pacing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_doctor_reset_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_doctor_v2.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_doctor_trial.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_session_event_queue.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_update_status.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_frame_pacing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_bitrate_provenance.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_bitrate_application.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_packet_trace_fields.cpp
    # PYROWORK01 BEGIN
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_pyrowave_work.cpp
    # PYROWORK01 END
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_session_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_clock_proof.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_compositor_identity.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_source_time.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_source_pacing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_trace.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_vrr_epoch_authority.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_numeric_decode.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND TEST_SUPPORT_SOURCES
        ${CMAKE_SOURCE_DIR}/src/platform/linux/capture_producer_sync.cpp)
    # update_status.cpp reads the host update helper through the container host adapter. Its
    # process runner is replaced by a failing fixture so misc.cpp stays out of the fast target.
    list(APPEND TEST_SUPPORT_SOURCES
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_container_host.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/gamescope_build.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/gamescope_session_helper.cpp
        ${CMAKE_SOURCE_DIR}/tests/fixtures/process_argv_capture_refusal.cpp)
    list(APPEND TEST_FAST_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/test_capture_producer_sync.cpp)
    if(POLARIS_ENABLE_VULKAN)
        list(APPEND TEST_FAST_SOURCES
            ${CMAKE_SOURCE_DIR}/tests/unit/test_vulkan_capture_admission.cpp)
    endif()
endif()

if (NOT WIN32 AND NOT APPLE)
    list(APPEND TEST_FAST_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/test_linux_executable_path.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_output_layout.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_wlgrab_capture_policy.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_wlgrab_frame_source.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_wlgrab_pixel_copy.cpp
    )
endif()

if (NOT WIN32)
    list(APPEND TEST_FAST_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_process.cpp
    )
endif()

set(TEST_AUDIT_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/integration/test_config_consistency.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_locale_consistency.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_virtual_input_udev_contract.cpp
)

set(TEST_PLATFORM_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_commands.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_common.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_cage_display_router.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_default_render_device.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_desktop_takeover.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_display_topology.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_cuda_gl_encode_device.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_cuda_ram_encode_device.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_game_mode_host.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_game_mode_repaint.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_game_mode_feedback.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_pipewire_producer_graph.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_pipewire_producer_remote.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_steam_title_process.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_epic_process.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_user_unit_override.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_kms_enable.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_kms_capture_readiness.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_session_helper.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_graphics.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_labwc_startup_diagnostics.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_linux_process_argv.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_portal_grab_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_private_session_attach.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_flatpak_session_instances.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_private_app_stop.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_private_session_input.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_session_manager.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_pyrowave_encode.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_virtual_display.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_vulkan_encode_capture.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_vulkan_loader.cpp
)

if (NOT WIN32 AND NOT APPLE)
    list(APPEND TEST_PLATFORM_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_input_seat_isolation.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamepad_isolation.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_epic_appimage_stage.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamepad_node_readiness.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_input_group_access.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_ei_virtual_input.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_wayland_virtual_input.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_wayland_monitor_layout.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_absolute_input_source.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_kwin_permission_entries.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_compositor_identity_channel.cpp
    )
endif()

if(LIBVA_FOUND)
    list(APPEND TEST_PLATFORM_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_vaapi_tuning.cpp
    )
endif()

if(LIBDRM_FOUND AND LIBCAP_FOUND)
    list(APPEND TEST_PLATFORM_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_kms_named_binding.cpp
    )
endif()

set(TEST_INPUT_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_input_packet.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gamepad_feedback_router.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mouse.cpp
)

set(TEST_CONFIG_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_config_parser.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_device_db.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_profile.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_display_device.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_entry_handler.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_launcher_identity.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_proc_env_locking.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_process_migration.cpp
)

set(TEST_PAIRING_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_http_pairing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recording_authorization.cpp
)

set(TEST_HTTP_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_builtin_artwork_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_play_history.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_native_reception.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_native_reception_scope.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_epic_setup_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_epic_provider_lock_order.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_config_refusal_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_nova_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recording_async_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recording_status_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recording_continuous_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_apps_stats_contention.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_lookup_routes.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_nvhttp_tls_close.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_live_tuning_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_frame_feedback_scope.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_doctor_ai_explanation_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_httpcommon.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_mode_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_space_launch_mode_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_bitrate_units.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_response_status.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_watch_mode.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_display_inventory_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kernel_gpu_lines.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_port_holder.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_emulator_library.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_rom_folder_routes.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_session_key.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_crypto_cipher.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_otp_claim.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_session_stop_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_settings_projection_contract.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_setup_reports.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_app_artwork_routes.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_library_artwork_route.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_artwork_sweep.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_sweep_predicate.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_sweep_routes.cpp
)

set(TEST_NETWORK_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_network.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_tailscale_connection.cpp
)

set(TEST_AUDIO_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_audio.cpp
)

set(TEST_STREAM_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_async.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_continuous.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_continuous_async.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_keyframe_recovery.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_provenance.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_packet_owner.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_packet_session.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_live_tuning.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_live_tuning_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_live_tuning_acceptance.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_adaptive_bitrate.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_bitrate.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_applied_pacing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_ai_optimizer.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_ai_claude_cli.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_ai_provider_http.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_settings_metadata.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_display_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recovery_doctor_actions.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_stats.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_save.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_window.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pyrowave_advice.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_capture_provenance.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_mode_adaptive_sync.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pipewire_producer_binding.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_source_pacing.cpp
)

if (NOT WIN32 AND NOT APPLE)
    list(APPEND TEST_STREAM_SOURCES
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_stream_send_cancellation.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_activation.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_coordinator.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_runtime.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_worker_adapter.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_controller_runtime.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_controller_production.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_library.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_profile_catalog.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_launch_service.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_setup.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_runtime.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_nvidia_libraries.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_runtime_move.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_setup_service.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_gpu_nodes.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_spaces_host_admin.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_container_host.cpp
        ${CMAKE_SOURCE_DIR}/tests/integration/test_multiseat_physical.cpp
    )
endif()

set(TEST_VIDEO_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video_lifecycle_hardware.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_nvenc_cuda.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_video.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cbs.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_media_capabilities.cpp
)

# Copy files needed for config consistency tests to build directory
# This ensures both CLI and CLion can access the same files relative to the test executable
# Using configure_file ensures files are copied when they change between builds
set(INTEGRATION_TEST_FILES
    "src/config.cpp"
    "src/confighttp_validation.cpp"
    "src_assets/common/assets/web/views/ConfigView.vue"
    "docs/configuration.md"
    "src_assets/common/assets/web/public/assets/locale/en.json"
    "src_assets/common/assets/web/configs/tabs/General.vue"
    "src_assets/linux/misc/60-polaris.rules"
)

foreach(file ${INTEGRATION_TEST_FILES})
    configure_file(
        "${CMAKE_SOURCE_DIR}/${file}"
        "${CMAKE_CURRENT_BINARY_DIR}/${file}"
        COPYONLY
    )
endforeach()

# Copy all locale files for locale consistency tests
# Use a custom command to properly handle both adding and removing files
set(LOCALE_SRC_DIR "${CMAKE_SOURCE_DIR}/src_assets/common/assets/web/public/assets/locale")
set(LOCALE_DST_DIR "${CMAKE_CURRENT_BINARY_DIR}/src_assets/common/assets/web/public/assets/locale")
add_custom_target(sync_locale_files ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LOCALE_DST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${LOCALE_DST_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${LOCALE_SRC_DIR}" "${LOCALE_DST_DIR}"
    COMMENT "Synchronizing locale files for tests"
    VERBATIM
)

function(apply_polaris_test_target_settings target_name)
    set_target_properties(${target_name} PROPERTIES CXX_STANDARD 23)
    set_target_properties(${target_name} PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

    foreach(dep ${POLARIS_TARGET_DEPENDENCIES})
        add_dependencies(${target_name} ${dep})
    endforeach()

    add_dependencies(${target_name} sync_locale_files)
    target_compile_definitions(${target_name} PUBLIC ${POLARIS_DEFINITIONS} ${TEST_DEFINITIONS})
    target_compile_options(${target_name} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${POLARIS_COMPILE_OPTIONS}>;$<$<COMPILE_LANGUAGE:CUDA>:${POLARIS_COMPILE_OPTIONS_CUDA};-std=c++17>)
endfunction()

function(configure_polaris_test_object_library target_name)
    add_library(${target_name} OBJECT ${ARGN})
    apply_polaris_test_target_settings(${target_name})
    target_link_libraries(${target_name}
            PRIVATE
            ${POLARIS_EXTERNAL_LIBRARIES}
            ${PLATFORM_LIBRARIES})
endfunction()

function(configure_polaris_test_target target_name)
    add_executable(${target_name} ${ARGN})
    apply_polaris_test_target_settings(${target_name})
    target_link_libraries(${target_name}
            ${POLARIS_EXTERNAL_LIBRARIES}
            gtest
            ${PLATFORM_LIBRARIES})
    target_link_options(${target_name} PRIVATE)
    add_test(NAME ${target_name} COMMAND ${target_name})
    set_tests_properties(${target_name} PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    if (WIN32)
        set_target_properties(${target_name} PROPERTIES LINK_SEARCH_START_STATIC 1)
    endif ()
endfunction()

function(configure_polaris_full_test_target target_name)
    configure_polaris_test_target(${target_name}
        $<TARGET_OBJECTS:test_polaris_main_objects>
        $<TARGET_OBJECTS:test_polaris_runtime_objects>
        ${ARGN}
    )
endfunction()

configure_polaris_test_object_library(test_polaris_main_objects
    ${TEST_MAIN_SOURCE}
)

# Pure artwork resolver coverage intentionally avoids POLARIS_EXTERNAL_LIBRARIES.
# This target remains linkable when the full runtime's optional system libraries
# are unavailable (for example, a missing static Boost.Filesystem archive).
add_executable(test_game_artwork
    ${CMAKE_SOURCE_DIR}/src/game_artwork.cpp
    ${CMAKE_SOURCE_DIR}/src/game_artwork_override.cpp
    ${CMAKE_SOURCE_DIR}/src/game_artwork_manual.cpp
    ${CMAKE_SOURCE_DIR}/src/game_artwork_provider.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_artwork.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_artwork_override.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_artwork_manual.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_artwork_provider.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_artwork_executor.cpp
)
set_target_properties(test_game_artwork PROPERTIES
    CXX_STANDARD 23
    INTERPROCEDURAL_OPTIMIZATION OFF
)
target_link_libraries(test_game_artwork PRIVATE
    gtest_main
    nlohmann_json::nlohmann_json
)
add_test(NAME test_game_artwork COMMAND test_game_artwork)

# Keep the multiseat test executable independent of the current singleton
# runtime. Linux adds the Podman adapter contract and its JSON inventory
# parser; the IPC proof uses only OpenSSL's crypto primitive.
add_executable(test_multiseat_runtime
    ${CMAKE_SOURCE_DIR}/src/multiseat_runtime.cpp
    ${CMAKE_SOURCE_DIR}/src/multiseat_worker_broker.cpp
    ${CMAKE_SOURCE_DIR}/src/multiseat_worker_protocol.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_multiseat_runtime.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_multiseat_worker_broker.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_multiseat_worker_protocol.cpp
)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(test_multiseat_runtime PRIVATE
        ${CMAKE_SOURCE_DIR}/src/platform/linux/input/inputtino_multiseat_backend.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_input_protocol.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_input_authority.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_moonlight_input_adapter.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_moonlight_session_bridge.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_moonlight_session_adapters.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_moonlight_live_session.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_container_backend.cpp
        # The backend logs a refused worker start; this target does not link src/logging.cpp.
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/multiseat_runtime_loggers.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_profile_network.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_worker_authority.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_worker_client.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_worker_media_pump.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/linux/multiseat_worker_coordinator.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_multiseat_input_authority.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_virtual_gamepad_hid_identity.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_virtual_input_udev_contract.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_input_protocol.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_input_adapter.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_session_bridge.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_session_adapters.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_moonlight_live_session.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_inputtino_multiseat_backend.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_container_backend.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_worker_authority.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_worker_client.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_worker_media_pump.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_multiseat_worker_coordinator.cpp
    )
endif()
set_target_properties(test_multiseat_runtime PROPERTIES
    CXX_STANDARD 23
    INTERPROCEDURAL_OPTIMIZATION OFF
)
target_compile_options(test_multiseat_runtime PRIVATE ${POLARIS_COMPILE_OPTIONS})
target_link_libraries(test_multiseat_runtime PRIVATE
    gtest_main
    OpenSSL::Crypto
)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(test_multiseat_runtime PRIVATE
        POLARIS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    # The Linux sources include src/platform/common.h, which needs Boost.Process.
    # When the system Boost is too old the project fetches a modular Boost whose
    # process headers are only reachable through its imported targets, so link
    # the same Boost libraries every other test target links.
    target_link_libraries(test_multiseat_runtime PRIVATE
        inputtino::libinputtino
        nlohmann_json::nlohmann_json
        ${Boost_LIBRARIES}
    )
endif()
add_test(NAME test_multiseat_runtime COMMAND test_multiseat_runtime)

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(POLARIS_TEST_GO_EXECUTABLE go)
    # The fixture is built with GOTOOLCHAIN=local, so the Go that is found must
    # already satisfy the go directive in multiseat_worker/go.mod. Distributions
    # that ship an older Go (Ubuntu 24.04 has 1.22) skip the fixture and its
    # tests instead of failing the whole build.
    set(POLARIS_MULTISEAT_GO_INTEROP_SUPPORTED FALSE)
    if(POLARIS_TEST_GO_EXECUTABLE)
        file(STRINGS "${CMAKE_SOURCE_DIR}/multiseat_worker/go.mod"
            POLARIS_MULTISEAT_GO_DIRECTIVE
            REGEX "^go [0-9]+(\\.[0-9]+)*$" LIMIT_COUNT 1)
        string(REGEX REPLACE "^go " "" POLARIS_MULTISEAT_GO_REQUIRED
            "${POLARIS_MULTISEAT_GO_DIRECTIVE}")
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E env GOTOOLCHAIN=local
                    ${POLARIS_TEST_GO_EXECUTABLE} env GOVERSION
            OUTPUT_VARIABLE POLARIS_MULTISEAT_GO_FOUND
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE POLARIS_MULTISEAT_GO_VERSION_RESULT
            ERROR_QUIET)
        # GOVERSION reads like go1.22.2, go1.24rc1, or go1.26.7-X:nodwarf5.
        string(REGEX MATCH "^go([0-9]+(\\.[0-9]+)*)" POLARIS_MULTISEAT_GO_MATCH
            "${POLARIS_MULTISEAT_GO_FOUND}")
        set(POLARIS_MULTISEAT_GO_FOUND_VERSION "${CMAKE_MATCH_1}")
        if(POLARIS_MULTISEAT_GO_VERSION_RESULT EQUAL 0
                AND POLARIS_MULTISEAT_GO_REQUIRED
                AND POLARIS_MULTISEAT_GO_FOUND_VERSION
                AND NOT POLARIS_MULTISEAT_GO_FOUND_VERSION VERSION_LESS
                    POLARIS_MULTISEAT_GO_REQUIRED)
            set(POLARIS_MULTISEAT_GO_INTEROP_SUPPORTED TRUE)
        else()
            message(STATUS
                "Skipping the multiseat Go interop fixture: "
                "${POLARIS_TEST_GO_EXECUTABLE} reports go "
                "'${POLARIS_MULTISEAT_GO_FOUND_VERSION}' and multiseat_worker/go.mod "
                "requires go ${POLARIS_MULTISEAT_GO_REQUIRED} with GOTOOLCHAIN=local")
        endif()
    endif()
    if(POLARIS_MULTISEAT_GO_INTEROP_SUPPORTED)
        set(POLARIS_MULTISEAT_GO_INTEROP_BINARY
            "${CMAKE_CURRENT_BINARY_DIR}/polaris-multiseat-go-interop-server")
        file(GLOB_RECURSE POLARIS_MULTISEAT_GO_TEST_SOURCES CONFIGURE_DEPENDS
            "${CMAKE_SOURCE_DIR}/multiseat_worker/*.go"
            "${CMAKE_SOURCE_DIR}/multiseat_worker/go.mod"
            "${CMAKE_SOURCE_DIR}/multiseat_worker/internal/seatruntime/testdata/*.json")
        add_custom_command(
            OUTPUT "${POLARIS_MULTISEAT_GO_INTEROP_BINARY}"
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/multiseat_worker"
            COMMENT "Building native C++/Go multiseat interop fixture"
            COMMAND ${CMAKE_COMMAND} -E env
                    CGO_ENABLED=0 GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off
                    ${POLARIS_TEST_GO_EXECUTABLE} test -c -trimpath
                    -o "${POLARIS_MULTISEAT_GO_INTEROP_BINARY}" .
            DEPENDS ${POLARIS_MULTISEAT_GO_TEST_SOURCES}
            VERBATIM)
        add_custom_target(polaris-multiseat-go-interop-fixture
            DEPENDS "${POLARIS_MULTISEAT_GO_INTEROP_BINARY}")
        add_dependencies(test_multiseat_runtime polaris-multiseat-go-interop-fixture)
        target_sources(test_multiseat_runtime PRIVATE
            ${CMAKE_SOURCE_DIR}/tests/integration/test_multiseat_worker_interop.cpp)
        target_compile_definitions(test_multiseat_runtime PRIVATE
            POLARIS_MULTISEAT_GO_INTEROP_BINARY="${POLARIS_MULTISEAT_GO_INTEROP_BINARY}")
        add_test(
            NAME polaris_multiseat_worker_go
            COMMAND ${CMAKE_COMMAND} -E env
                    GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off
                    ${POLARIS_TEST_GO_EXECUTABLE} test -trimpath ./...
        )
        set_tests_properties(polaris_multiseat_worker_go PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/multiseat_worker"
        )
    endif()
endif()

configure_polaris_test_target(${PROJECT_NAME}
    $<TARGET_OBJECTS:test_polaris_main_objects>
    ${TEST_SUPPORT_SOURCES}
    ${TEST_FAST_SOURCES}
)
# Release links with --gc-sections, which drops unreferenced code together with its undefined
# references, so a missing fast support source only failed Debug builds. Keeping every section
# makes a Release build of this target fail the same way.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(${PROJECT_NAME} PRIVATE -Wl,--no-gc-sections)
endif()

# Compile the instrumented parser as C, privately to the selected fast test path.
# Keep allocator hooks and private symbol prefixes out of production targets.
set_source_files_properties(${CMAKE_SOURCE_DIR}/tests/fixtures/rtsp_option_ownership.c PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/generated/moonlight-common-c"
    COMPILE_DEFINITIONS "POLARIS_RTSP_PARSER_SOURCE=\"${POLARIS_RTSP_PARSER_SOURCE}\"")

add_test(
    NAME polaris_prepared_ffmpeg_cmake
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/tests/cmake/test_prepared_ffmpeg.cmake
)

if (UNIX AND NOT APPLE)
    add_test(
        NAME polaris_invalid_locale_startup
        COMMAND ${CMAKE_COMMAND} -E env
                LANG=zz_ZZ.UTF-8
                LC_ALL=zz_ZZ.UTF-8
                $<TARGET_FILE:polaris> --version
    )
    add_test(
        NAME polaris_setup_host_home_isolation
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_TEST_BINARY=$<TARGET_FILE:polaris>
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_setup_host_home_isolation.sh
    )
endif()

if (UNIX)
    add_test(
        NAME polaris_gamescope_runtime_shell
        COMMAND bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_runtime_shell.sh
    )
    add_test(
        NAME polaris_gamescope_session_stop_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_session_stop_shell.sh
    )
    add_test(
        NAME polaris_gamescope_primary_child_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_primary_child_shell.sh
    )
    add_test(
        NAME polaris_install_gamescope_stack_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_install_gamescope_stack_shell.sh
    )
    add_test(
        NAME polaris_private_config_seeder
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                python3 -B ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_seed_config.py
    )
    add_test(
        NAME polaris_gamescope_session_geometry_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_session_geometry_shell.sh
    )
    add_test(
        NAME polaris_gamescope_composite_cursor_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_composite_cursor_shell.sh
    )
    add_test(
        NAME polaris_gamescope_session_layers_shell
        COMMAND ${CMAKE_COMMAND} -E env
                POLARIS_SOURCE_DIR=${CMAKE_SOURCE_DIR}
                bash ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_gamescope_session_layers_shell.sh
    )
endif()

if (BUILD_FULL_TESTS)
    configure_polaris_test_object_library(test_polaris_runtime_objects
        ${POLARIS_SOURCES}
    )

    configure_polaris_test_target(test_polaris_audit
        $<TARGET_OBJECTS:test_polaris_main_objects>
        ${TEST_AUDIT_SUPPORT_SOURCES}
        ${TEST_AUDIT_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_platform
        ${TEST_PLATFORM_SOURCES}
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PIPEWIRE_FOUND AND GIO_FOUND AND GIO_UNIX_FOUND)
        add_executable(pipewire_remote_producer fixtures/pipewire_remote_producer.cpp)
        target_include_directories(pipewire_remote_producer SYSTEM PRIVATE ${PIPEWIRE_INCLUDE_DIRS})
        target_link_libraries(pipewire_remote_producer PRIVATE ${PIPEWIRE_LIBRARIES})
        target_compile_definitions(test_polaris_platform PRIVATE
            POLARIS_PIPEWIRE_REMOTE_PRODUCER_PATH="$<TARGET_FILE:pipewire_remote_producer>")
        add_dependencies(test_polaris_platform pipewire_remote_producer)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND POLARIS_ENABLE_VULKAN)
        add_test(NAME polaris_vulkan_device_lifecycle
            COMMAND test_polaris_platform --gtest_filter=VulkanDeviceLifecycleTests.*)
        set_tests_properties(polaris_vulkan_device_lifecycle PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            LABELS "requires-gpu")
        if(POLARIS_ENABLE_PORTAL)
            # These real MemFd producer cases need neither a compositor nor a
            # usable GPU. Keep their selection separate from the GPU graph gate
            # so ordinary CI can exercise reuse and live size renegotiation.
            add_test(NAME polaris_pipewire_shm_lifecycle
                COMMAND test_polaris_platform
                    --gtest_filter=PipeWireProducerPoolTests.ProducerWithoutModifierNegotiatesUsableShmAndReusesPixels:PipeWireProducerPoolTests.RealShmSizeChangeRequestsReinitAndNewCaptureReadsNewPixels)
            set_tests_properties(polaris_pipewire_shm_lifecycle PROPERTIES
                WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                TIMEOUT 15
                LABELS "pipewire")
            add_test(NAME polaris_pipewire_producer_pool
                COMMAND test_polaris_platform --gtest_filter=PipeWireProducerPoolTests.*)
            set_tests_properties(polaris_pipewire_producer_pool PROPERTIES
                WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                TIMEOUT 60
                LABELS "requires-gpu;pipewire")
        endif()
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND POLARIS_ENABLE_PYROWAVE)
        target_sources(test_polaris_platform PRIVATE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_pyrowave_session_serialization.cpp)
        target_link_options(test_polaris_platform PRIVATE
            -Wl,--wrap=pyrowave_encoder_encode_gpu_scaled_synchronous
            -Wl,--wrap=pyrowave_encoder_encode_cpu_synchronous
            -Wl,--wrap=pyrowave_encoder_create
            -Wl,--wrap=pyrowave_encoder_destroy)
    endif()
    if(CUDA_FOUND)
        target_include_directories(test_polaris_platform SYSTEM PRIVATE ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES})
    endif()

    configure_polaris_full_test_target(test_polaris_input
        ${TEST_INPUT_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_config
        ${TEST_CONFIG_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_steam_shutdown
        ${CMAKE_SOURCE_DIR}/tests/unit/test_steam_shutdown_state_machine.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_desktop_steam.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_prelaunch_transition.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_steamos_session.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_owned_child.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_desktop_steam_lifetime.cpp
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND GIO_FOUND AND GIO_UNIX_FOUND)
        # #204: the GIO reader, the SteamOS adapter and the coordinator over a fake bus and child.
        target_sources(test_polaris_steam_shutdown PRIVATE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_steamos_bus.cpp)
    endif()

    configure_polaris_full_test_target(test_polaris_pairing
        ${TEST_PAIRING_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_http
        ${TEST_HTTP_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_network
        ${TEST_NETWORK_SOURCES}
    )

    configure_polaris_full_test_target(test_polaris_audio
        ${TEST_AUDIO_SOURCES}
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(test_polaris_audio PRIVATE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/test_audio_process_id.cpp)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # In-process libx264/libx265 CPU encoder fixtures (#363): Linux only, where the pinned
        # archive's registrations were observed. Kept out of test_polaris_video's codec wrappers.
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_encoder_fixture.cpp)
        # Positive CBS stream reads and exact raw replay-save readback of the same real fixture
        # packets (#365): Linux only, next to the #363 fixture whose encoder support it copies.
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_bitstream.cpp)
        # Negative and later-key inputs built from the same real fixture packets (#369 under #329):
        # Linux only; reuses the #365 support header unchanged.
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_bitstream_negative.cpp)
        # Real-codec replay cap trim and keyframe realignment (test-only, under #329).
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_bitstream_window.cpp)
        # Real-codec replay duration expiry and keyframe realignment (test-only, #375 under #329).
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_bitstream_expiry.cpp)
        # Supplied tap times kept beside real packets, live and held, through a byte-identical save
        # (test-only, #377 under #329); reuses the #365 support header unchanged.
        list(APPEND TEST_STREAM_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_recorder_bitstream_timing.cpp)
    endif()
    configure_polaris_full_test_target(test_polaris_stream
        ${TEST_STREAM_SOURCES}
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME polaris_recorder_encoder_fixture
            COMMAND test_polaris_stream --gtest_filter=RecorderEncoderFixtureTests.*)
        set_tests_properties(polaris_recorder_encoder_fixture PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        add_test(NAME polaris_recorder_bitstream
            COMMAND test_polaris_stream --gtest_filter=RecorderBitstreamTests.*)
        set_tests_properties(polaris_recorder_bitstream PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        # Raw per-case evidence (#369): each case creates its own directory under this one
        # exclusively, so a run needs a fresh build directory or an emptied evidence directory.
        set(POLARIS_RECORDER_NEGATIVE_EVIDENCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/recorder-negative-evidence)
        file(MAKE_DIRECTORY ${POLARIS_RECORDER_NEGATIVE_EVIDENCE_DIR})
        add_test(NAME polaris_recorder_bitstream_negative
            COMMAND test_polaris_stream --gtest_filter=RecorderBitstreamNegativeTests.*)
        set_tests_properties(polaris_recorder_bitstream_negative PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            ENVIRONMENT "POLARIS_RECORDER_NEGATIVE_EVIDENCE_DIR=${POLARIS_RECORDER_NEGATIVE_EVIDENCE_DIR}")
        set(POLARIS_RECORDER_WINDOW_EVIDENCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/recorder-window-evidence)
        file(MAKE_DIRECTORY ${POLARIS_RECORDER_WINDOW_EVIDENCE_DIR})
        add_test(NAME polaris_recorder_bitstream_window
            COMMAND test_polaris_stream --gtest_filter=RecorderBitstreamWindowTests.*)
        set_tests_properties(polaris_recorder_bitstream_window PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            ENVIRONMENT "POLARIS_RECORDER_WINDOW_EVIDENCE_DIR=${POLARIS_RECORDER_WINDOW_EVIDENCE_DIR}")
        set(POLARIS_RECORDER_EXPIRY_EVIDENCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/recorder-expiry-evidence)
        file(MAKE_DIRECTORY ${POLARIS_RECORDER_EXPIRY_EVIDENCE_DIR})
        add_test(NAME polaris_recorder_bitstream_expiry
            COMMAND test_polaris_stream --gtest_filter=RecorderBitstreamExpiryTests.*)
        set_tests_properties(polaris_recorder_bitstream_expiry PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            ENVIRONMENT "POLARIS_RECORDER_EXPIRY_EVIDENCE_DIR=${POLARIS_RECORDER_EXPIRY_EVIDENCE_DIR}")
        set(POLARIS_RECORDER_TIMING_EVIDENCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/recorder-timing-evidence)
        file(MAKE_DIRECTORY ${POLARIS_RECORDER_TIMING_EVIDENCE_DIR})
        add_test(NAME polaris_recorder_bitstream_timing
            COMMAND test_polaris_stream --gtest_filter=RecorderBitstreamTimingTests.*)
        set_tests_properties(polaris_recorder_bitstream_timing PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
            ENVIRONMENT "POLARIS_RECORDER_TIMING_EVIDENCE_DIR=${POLARIS_RECORDER_TIMING_EVIDENCE_DIR}")
    endif()
    # Recorder mode publication uses the real configuration path without opening a recording.
    add_test(NAME polaris_recorder_mode_publication
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderModeTests.*)
    set_tests_properties(polaris_recorder_mode_publication PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Replay bounds and session lifetime use fixture-owned memory and synthetic files.
    add_test(NAME polaris_recorder_replay_lifecycle
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderReplayBufferTests.*:StreamPacketSessionTests.*)
    set_tests_properties(polaris_recorder_replay_lifecycle PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Replay saves use deterministic storage boundaries and fixture-owned files.
    add_test(NAME polaris_recorder_replay_save
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderReplaySaveTests.*)
    set_tests_properties(polaris_recorder_replay_save PROPERTIES
      WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

    # Replay-window accounting uses controlled arrival times and immutable save snapshots.
    add_test(NAME polaris_recorder_replay_window
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderReplayWindowTests.*)
    set_tests_properties(polaris_recorder_replay_window PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Cross-thread admitted-save ownership must remain a portable required gate.
    add_test(NAME polaris_recorder_replay_async
        COMMAND test_polaris_stream --gtest_filter=RecorderAsyncSaveTests.*)
    set_tests_properties(polaris_recorder_replay_async PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Continuous ownership and exclusive output use synthetic packets and owned files.
    add_test(NAME polaris_recorder_continuous_ownership
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderContinuousOwnershipTests.*)
    set_tests_properties(polaris_recorder_continuous_ownership PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Real production admission must stay independent of held continuous storage.
    add_test(NAME polaris_recorder_continuous_async
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderContinuousAsyncTests.*)
    set_tests_properties(polaris_recorder_continuous_async PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Keyframe recovery requests use real session mail events and fixture-owned files.
    add_test(NAME polaris_recorder_keyframe_recovery
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderKeyframeRecoveryTests.*)
    set_tests_properties(polaris_recorder_keyframe_recovery PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    # Passive replay provenance (#359): evidence beside each payload, fixture-owned files only.
    add_test(NAME polaris_recorder_provenance
        COMMAND test_polaris_stream --gtest_filter=StreamRecorderProvenanceTests.*)
    set_tests_properties(polaris_recorder_provenance PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    if(POLARIS_ENABLE_RECORDER_COST_PROBE)
        # Report-only recorder cost probe (#357, docs/recorder_cost.md), opted in above. Its own
        # executable over the shared full runtime, so no required suite's binary changes. Each case
        # creates one new JSON record in the directory below and fails if it already exists.
        configure_polaris_full_test_target(test_polaris_recorder_cost
            ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_recorder_cost_probe.cpp
        )
        if(NOT POLARIS_RECORDER_COST_SOURCE_SHA)
            execute_process(COMMAND git rev-parse HEAD
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE POLARIS_RECORDER_COST_SOURCE_SHA
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
        endif()
        set(POLARIS_RECORDER_COST_OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/recorder-cost)
        file(MAKE_DIRECTORY ${POLARIS_RECORDER_COST_OUTPUT_DIR})
        set_tests_properties(test_polaris_recorder_cost PROPERTIES
            ENVIRONMENT "POLARIS_RECORDER_COST_OUTPUT_DIR=${POLARIS_RECORDER_COST_OUTPUT_DIR};POLARIS_RECORDER_COST_SOURCE_SHA=${POLARIS_RECORDER_COST_SOURCE_SHA}")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND POLARIS_ENABLE_PYROWAVE)
        # These exercise the actual encode loop with an in-memory display and
        # deterministic session refusals. No GPU, compositor or stream is opened.
        add_test(NAME polaris_encoder_initialization_termination
            COMMAND test_polaris_stream --gtest_filter=StreamControlTerminationTests.*)
        set_tests_properties(polaris_encoder_initialization_termination PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_options(test_polaris_stream PRIVATE
            "-Wl,--wrap=sendmsg" "-Wl,--wrap=sendmmsg" "-Wl,--wrap=poll")
        if(POLARIS_MULTISEAT_GO_INTEROP_SUPPORTED)
            add_dependencies(test_polaris_stream polaris-multiseat-go-interop-fixture)
            target_sources(test_polaris_stream PRIVATE
                ${CMAKE_SOURCE_DIR}/tests/integration/test_multiseat_worker_interop.cpp)
            target_compile_definitions(test_polaris_stream PRIVATE
                POLARIS_WORKER_STREAM_INTEROP
                POLARIS_MULTISEAT_GO_INTEROP_BINARY="${POLARIS_MULTISEAT_GO_INTEROP_BINARY}")
        endif()
    endif()

    configure_polaris_full_test_target(test_polaris_video
        ${TEST_VIDEO_SOURCES}
    )
    # Linked FFmpeg codec registration inventory (#361): lookups only, nothing opened or decoded.
    add_test(NAME polaris_recorder_media_capabilities
        COMMAND test_polaris_video --gtest_filter=RecorderMediaCapabilitiesTests.*)
    set_tests_properties(polaris_recorder_media_capabilities PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Deterministic capture ownership checks use the production conversion
        # adapter without opening a GPU, display or PipeWire daemon.
        add_test(NAME polaris_capture_lease_lifetime
            COMMAND test_polaris_video --gtest_filter=VideoCaptureLeaseTests.*)
        set_tests_properties(polaris_capture_lease_lifetime PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_library(encoder_probe_provider_fixture SHARED fixtures/encoder_probe_provider.cpp)
        add_dependencies(test_polaris_video encoder_probe_provider_fixture)
        target_compile_definitions(test_polaris_video PRIVATE
            POLARIS_PROBE_PROVIDER_FIXTURE="$<TARGET_FILE:encoder_probe_provider_fixture>")
        target_sources(test_polaris_video PRIVATE
            ${CMAKE_SOURCE_DIR}/tests/unit/test_avcodec_session_lifecycle.cpp)
        target_link_options(test_polaris_video PRIVATE
            -Wl,--wrap=avcodec_send_frame
            -Wl,--wrap=avcodec_receive_packet
            -Wl,--wrap=avcodec_free_context)
    endif()

    # Keep the historical target name as a build aggregate while the runtime coverage
    # lives in smaller executables that are easier to run and debug independently.
    add_custom_target(test_polaris_full
        DEPENDS
            test_polaris_audit
            test_polaris_platform
            test_polaris_input
            test_polaris_config
            test_polaris_steam_shutdown
            test_polaris_pairing
            test_polaris_http
            test_polaris_network
            test_polaris_audio
            test_polaris_stream
            test_polaris_video
    )
endif ()

# Exercise actual inputtino code with private in-memory/socket transports.
if(UNIX AND NOT APPLE)
    add_subdirectory(fixtures/inputtino)
    if(TARGET granite-volk)
        add_subdirectory(fixtures/volk_link)
    endif()
endif()
