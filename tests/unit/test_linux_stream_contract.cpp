#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

namespace {
  std::string read_source(const std::filesystem::path &relative) {
    std::ifstream input(std::filesystem::path(POLARIS_SOURCE_DIR) / relative);
    std::ostringstream output;
    output << input.rdbuf();
    return output.str();
  }
}

TEST(LinuxStreamContractTests, ReconnectRetiresOldPipeWireGenerationBeforeReplacement) {
  const auto portal = read_source("src/platform/linux/portal_grab.cpp");
  const auto pipewire = read_source("src/platform/linux/pipewire_capture.cpp");
  ASSERT_FALSE(portal.empty());
  ASSERT_FALSE(pipewire.empty());

  // Signature may be split across lines; match the declarator only.
  const auto ensure = portal.find("ensure_global_capture(");
  const auto ensure_end = portal.find("// -----------------------------------------------------------------------", ensure);
  ASSERT_NE(ensure, std::string::npos);
  ASSERT_NE(ensure_end, std::string::npos);
  const auto body = portal.substr(ensure, ensure_end - ensure);
  const auto retire = body.find("retired_capture = std::move(g_media.capture)");
  const auto shutdown = body.find("retired_capture->shutdown()", retire);
  const auto replacement = body.find("g_media.capture = std::move(local)", shutdown);
  EXPECT_NE(body.find("g_capture_transition_mu"), std::string::npos);
  ASSERT_NE(retire, std::string::npos);
  ASSERT_NE(shutdown, std::string::npos);
  ASSERT_NE(replacement, std::string::npos);
  EXPECT_LT(retire, shutdown);
  EXPECT_LT(shutdown, replacement);

  EXPECT_NE(pipewire.find("void capture_t::shutdown()"), std::string::npos);
  EXPECT_NE(pipewire.find("active_dmabuf_leases_ == 0"), std::string::npos);
}

TEST(LinuxStreamContractTests, PipeWireDisconnectWaitsForBoundedProducerPause) {
  const auto source = read_source("src/platform/linux/pipewire_capture.cpp");
  ASSERT_FALSE(source.empty());

  const auto shutdown = source.find("void capture_t::shutdown()");
  const auto shutdown_end = source.find("bool capture_t::start()", shutdown);
  ASSERT_NE(shutdown, std::string::npos);
  ASSERT_NE(shutdown_end, std::string::npos);
  const auto body = source.substr(shutdown, shutdown_end - shutdown);

  const auto deactivate = body.find("pw_stream_set_active(stream_, false)");
  const auto pause_wait = body.find("stream_state_ == PW_STREAM_STATE_PAUSED", deactivate);
  const auto bounded_wait = body.find("frame_cv_.wait_for", deactivate);
  const auto flush = body.find("pw_stream_flush(stream_, false)", pause_wait);
  const auto disconnect = body.find("pw_stream_disconnect(stream_)", flush);
  ASSERT_NE(deactivate, std::string::npos);
  ASSERT_NE(bounded_wait, std::string::npos);
  ASSERT_NE(pause_wait, std::string::npos);
  ASSERT_NE(flush, std::string::npos);
  ASSERT_NE(disconnect, std::string::npos);
  EXPECT_LT(deactivate, bounded_wait);
  EXPECT_LT(bounded_wait, pause_wait);
  EXPECT_LT(pause_wait, flush);
  EXPECT_LT(flush, disconnect);
}

TEST(LinuxStreamContractTests, DmaBufIdentityTracksPipeWireBufferAllocationLifecycle) {
  const auto source = read_source("src/platform/linux/pipewire_capture.cpp");
  ASSERT_FALSE(source.empty());
  EXPECT_NE(source.find(".add_buffer = capture_t::on_add_buffer"), std::string::npos);
  EXPECT_NE(source.find(".remove_buffer = capture_t::on_remove_buffer"), std::string::npos);
  EXPECT_NE(source.find("allocate_buffer_key()"), std::string::npos);
  EXPECT_NE(source.find("descriptor->dmabuf_buffer_key = front_dmabuf_buffer_key_"), std::string::npos);
  EXPECT_EQ(source.find("reinterpret_cast<std::uintptr_t>(front_dmabuf_buffer_->buffer)"), std::string::npos);
  EXPECT_NE(source.find("front_info_.spa_format != raw_info.format"), std::string::npos);
  EXPECT_NE(source.find("front_info_.modifier != negotiated_modifier"), std::string::npos);
}

TEST(LinuxStreamContractTests, GamescopeOwnershipTransitionsUseOneCrossProcessLock) {
  const auto shell = read_source("nix/modules/polaris-gamescope-runtime-lib.sh");
  const auto runtime = read_source("src/platform/linux/stream_runtime_gamescope.cpp");
  ASSERT_FALSE(shell.empty());
  ASSERT_FALSE(runtime.empty());
  EXPECT_NE(shell.find("polaris-gamescope.lock"), std::string::npos);
  EXPECT_NE(shell.find("flock"), std::string::npos);
  EXPECT_NE(shell.find("POLARIS_MARKER_EXECUTABLE"), std::string::npos);
  EXPECT_NE(shell.find("gamescope|.gamescope-wrapped"), std::string::npos);
  EXPECT_NE(runtime.find("owner_transition_lock_t"), std::string::npos);
  EXPECT_NE(runtime.find("polaris-gamescope.lock"), std::string::npos);
  EXPECT_NE(runtime.find("POLARIS_GAMESCOPE_EXECUTABLE"), std::string::npos);
  const auto child_branch = runtime.find("if (child == 0)");
  const auto child_exec = runtime.find("execve(gamescope_executable.c_str()", child_branch);
  ASSERT_NE(child_branch, std::string::npos);
  ASSERT_NE(child_exec, std::string::npos);
  const auto child_body = runtime.substr(child_branch, child_exec - child_branch);
  EXPECT_NE(child_body.find("close_inherited_descriptors(inherited_fd_limit)"), std::string::npos);

  const auto marker_failure = runtime.find("if (!marker_written)");
  ASSERT_NE(marker_failure, std::string::npos);
  const auto failure_body = runtime.substr(marker_failure, 5000);
  const auto rollback = failure_body.find("rollback_spawned_private_group(child, leader_pidfd_)");
  const auto clear_state = failure_body.find("pid_ = 0");
  ASSERT_NE(rollback, std::string::npos);
  ASSERT_NE(clear_state, std::string::npos);
  EXPECT_LT(rollback, clear_state);
  EXPECT_NE(runtime.find("drain_private_process_group(child"), std::string::npos);
  EXPECT_NE(failure_body.find("preserving state"), std::string::npos);
}

TEST(LinuxStreamContractTests, PortalCapabilityDropRunsBeforeWorkerThreads) {
  const auto main = read_source("src/main.cpp");
  ASSERT_FALSE(main.empty());
  const auto prepare = main.find("portal_capability::prepare_process_for_capture(");
  const auto logging = main.find("logging::init(config::sunshine.min_log_level");
  const auto workers = main.find("task_pool.start(1)");
  ASSERT_NE(prepare, std::string::npos);
  ASSERT_NE(logging, std::string::npos);
  ASSERT_NE(workers, std::string::npos);
  // Before logging too: it starts a thread, capset() covers only the calling
  // thread, and the drop makes the whole process dumpable.
  EXPECT_LT(prepare, logging);
  EXPECT_LT(prepare, workers);
  // The KWin backend is part of the decision: KWin refuses a process that holds file capabilities.
  EXPECT_NE(main.find("config::video.linux_display.virtual_display_backend,\n    &capability_outcome", prepare), std::string::npos);
  const auto policy = read_source("src/platform/linux/portal_capability.cpp");
  const auto guard = policy.find("if (thread_count() != 1) {");
  const auto capset = policy.find("syscall(SYS_capset", guard);
  ASSERT_NE(guard, std::string::npos);
  ASSERT_NE(capset, std::string::npos);
}

TEST(LinuxStreamContractTests, PipeWireLoopCallbacksNeverTakeShutdownMutex) {
  const auto source = read_source("src/platform/linux/pipewire_capture.cpp");
  ASSERT_FALSE(source.empty());

  const auto callbacks_start = source.find("void capture_t::on_process(");
  const auto callbacks_end = source.find("void capture_t::set_terminal(", callbacks_start);
  ASSERT_NE(callbacks_start, std::string::npos);
  ASSERT_NE(callbacks_end, std::string::npos);
  const auto callbacks = source.substr(callbacks_start, callbacks_end - callbacks_start);

  EXPECT_EQ(callbacks.find("cap->queue_buffer("), std::string::npos);
  EXPECT_EQ(callbacks.find("\n        queue_buffer("), std::string::npos);
  EXPECT_NE(callbacks.find("queue_buffer_locked(replaced_buffer, replaced_generation)"), std::string::npos);
  EXPECT_NE(callbacks.find("cap->queue_buffer_locked(replaced_buffer, replaced_generation)"), std::string::npos);

  // Callbacks already hold the loop lock. Their shared return helper must
  // enqueue directly, without acquiring shutdown_mtx_ or calling the wrapper
  // that does so. Otherwise shutdown's opposite lock order deadlocks.
  const auto helper_start = source.find("void capture_t::queue_buffer_locked(");
  const auto helper_end = source.find("void capture_t::queue_buffer(", helper_start);
  ASSERT_NE(helper_start, std::string::npos);
  ASSERT_NE(helper_end, std::string::npos);
  const auto helper = source.substr(helper_start, helper_end - helper_start);
  EXPECT_EQ(helper.find("shutdown_mtx_"), std::string::npos);
  EXPECT_FALSE(std::regex_search(helper, std::regex(R"(queue_buffer\s*\()")));
  EXPECT_NE(helper.find("pw_stream_queue_buffer(stream_, buffer)"), std::string::npos);
}

TEST(LinuxStreamContractTests, RootMediaFenceSurvivesThroughCompositorTermination) {
  const auto media = read_source("src/platform/linux/session_media.cpp");
  const auto process = read_source("src/process.cpp");
  ASSERT_FALSE(media.empty());
  ASSERT_FALSE(process.empty());

  EXPECT_NE(media.find("wait_for_other_teardowns(teardown)"), std::string::npos);
  EXPECT_NE(media.find("return teardown;"), std::string::npos);
  EXPECT_EQ(media.find("teardown.reset()"), std::string::npos);

  const auto terminate = process.find("void proc_t::terminate_impl(");
  ASSERT_NE(terminate, std::string::npos);
  // Bound the whole function, rather than truncating it when a new teardown lane is added.
  const auto terminate_end = process.find("\n  }\n", terminate);
  ASSERT_NE(terminate_end, std::string::npos);
  const auto body = process.substr(terminate, terminate_end + 5 - terminate);
  // Function-scoped holder so the fence outlives early #ifdef blocks through undo.
  const auto fence = body.find("media_stop.fence = session_media::prepare_for_stop()");
  const auto compositor = body.find("terminate_isolated_session_generation()");
  ASSERT_NE(fence, std::string::npos);
  ASSERT_NE(compositor, std::string::npos);
  EXPECT_LT(fence, compositor);
}
