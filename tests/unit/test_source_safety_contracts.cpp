/**
 * @file tests/unit/test_source_safety_contracts.cpp
 * @brief Tree-wide invariants behind two bug classes this codebase has hit.
 *
 * Both were consistency failures rather than gaps in knowledge: the correct
 * helper already existed a few hundred lines away and one call site simply did
 * not reach for it. A review pass finds those once; a contract finds them every
 * time, including in code written later.
 *
 * These scan the whole of src/ rather than named files on purpose. A contract
 * that lists the files it knows about only ever covers the bugs already found.
 */
#include <array>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace {

  namespace fs = std::filesystem;

  struct source_file_t {
    std::string relative_path;
    std::string text;
  };

  std::vector<source_file_t> all_sources() {
    std::vector<source_file_t> sources;
    const fs::path root = fs::path {POLARIS_SOURCE_DIR} / "src";
    for (const auto &entry : fs::recursive_directory_iterator(root)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      const auto extension = entry.path().extension().string();
      if (extension != ".cpp" && extension != ".h") {
        continue;
      }
      std::ifstream input(entry.path());
      std::ostringstream contents;
      contents << input.rdbuf();
      sources.push_back({fs::relative(entry.path(), fs::path {POLARIS_SOURCE_DIR}).generic_string(), contents.str()});
    }
    return sources;
  }

  std::size_t line_of(const std::string &text, std::size_t offset) {
    return static_cast<std::size_t>(std::count(text.begin(), text.begin() + offset, '\n')) + 1;
  }

  /**
   * @brief Whether @p offset sits inside a double-quoted literal on its line.
   *
   * Log messages quote the names of the very things these contracts look for --
   * kmsgrab prints a `$(readlink -f ...)` setcap hint -- and a contract that
   * flags prose gets suppressed rather than obeyed.
   */
  bool inside_string_literal(const std::string &text, std::size_t offset) {
    const auto line_start = text.rfind('\n', offset);
    std::size_t cursor = line_start == std::string::npos ? 0 : line_start + 1;
    bool quoted = false;
    for (; cursor < offset; ++cursor) {
      if (text[cursor] == '\\') {
        ++cursor;
        continue;
      }
      if (text[cursor] == '"') {
        quoted = !quoted;
      }
    }
    return quoted;
  }

  /**
   * @brief Whether @p offset sits inside a line or block comment.
   *
   * Contracts scan source text rather than the compiler AST, so comments that
   * describe a guarded call must not be treated as executable code.
   */
  bool inside_comment(const std::string &text, std::size_t offset) {
    const auto line_start = text.rfind('\n', offset);
    const auto line_comment = text.find("//", line_start == std::string::npos ? 0 : line_start + 1);
    if (line_comment != std::string::npos && line_comment < offset) {
      return true;
    }
    const auto block_open = text.rfind("/*", offset);
    const auto block_close = text.rfind("*/", offset);
    return block_open != std::string::npos &&
           (block_close == std::string::npos || block_open > block_close);
  }

  /// Text between the parenthesis at @p open and its match, exclusive.
  std::string argument_expression(const std::string &text, std::size_t open) {
    std::size_t depth = 1;
    std::size_t cursor = open + 1;
    for (; cursor < text.size() && depth > 0; ++cursor) {
      if (text[cursor] == '(') {
        ++depth;
      } else if (text[cursor] == ')') {
        --depth;
      }
    }
    return text.substr(open + 1, cursor - open - 2);
  }

}  // namespace

TEST(SourceSafetyContracts, ShellCommandsBuiltByConcatenationAreEscaped) {
  // A config value reaching std::system unescaped turned "can edit settings"
  // into "can run commands". The fix was to escape; this keeps the next
  // concatenated shell call from being written without one.
  static const std::regex shell_call {R"((std::system|(^|[^\w_])popen)\s*\()"};

  std::vector<std::string> unescaped;
  for (const auto &source : all_sources()) {
    for (auto it = std::sregex_iterator(source.text.begin(), source.text.end(), shell_call);
         it != std::sregex_iterator();
         ++it) {
      const auto open = source.text.find('(', static_cast<std::size_t>(it->position()));
      const auto expression = argument_expression(source.text, open);

      // Only concatenation can smuggle a value in; a bare literal cannot.
      if (expression.find('+') == std::string::npos) {
        continue;
      }
      if (expression.find("shell_escape") != std::string::npos ||
          expression.find("shell_quote") != std::string::npos ||
          expression.find("url_escape") != std::string::npos) {
        continue;
      }

      // Some call sites escape where the string is built rather than where it
      // is run, which no source-level check can see. Those carry a marker
      // naming where the escaping happened, so adding one costs a written
      // justification at the site instead of a silent entry in a list here.
      const auto preamble_start = open < 400 ? 0 : open - 400;
      const auto preamble = source.text.substr(preamble_start, open - preamble_start);
      if (preamble.find("shell-escape-checked") != std::string::npos) {
        continue;
      }

      unescaped.push_back(source.relative_path + ":" + std::to_string(line_of(source.text, open)));
    }
  }

  // Every concatenated shell call escapes. A new one lands here rather than in
  // an audit, and the fix is to escape it -- not to extend this list.
  EXPECT_TRUE(unescaped.empty()) << [&] {
    std::ostringstream out;
    out << "concatenated shell call(s) without an escape helper:";
    for (const auto &site : unescaped) {
      out << "\n  " << site;
    }
    return out.str();
  }();
}

TEST(SourceSafetyContracts, PackageFortifyFilterFollowsTheGnuCompilerIdentity) {
  for (const auto *relative_path : {
         "packaging/linux/Arch/PKGBUILD",
         "packaging/linux/SteamOS/PKGBUILD"
       }) {
    std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / relative_path);
    ASSERT_TRUE(input.is_open()) << relative_path;
    std::ostringstream contents;
    contents << input.rdbuf();
    const auto text = contents.str();

    EXPECT_NE(text.find("-dM -E -x c++ /dev/null"), std::string::npos) << relative_path;
    EXPECT_NE(text.find("#define __GNUC__"), std::string::npos) << relative_path;
    EXPECT_NE(text.find("#define __clang__"), std::string::npos) << relative_path;
    EXPECT_EQ(text.find("-dumpfullversion"), std::string::npos) << relative_path;
  }
}

TEST(SourceSafetyContracts, DecimalParsingDoesNotConsultTheProcessLocale) {
  constexpr std::array forbidden {
    "std::stod(",
    "std::stof(",
    "std::stold(",
    "std::strtod(",
    "std::strtof(",
    "std::strtold(",
    "atof(",
  };

  std::vector<std::string> locale_sensitive;
  for (const auto &source : all_sources()) {
    for (const auto needle : forbidden) {
      std::size_t offset = 0;
      while ((offset = source.text.find(needle, offset)) != std::string::npos) {
        if (!inside_string_literal(source.text, offset) && !inside_comment(source.text, offset)) {
          locale_sensitive.push_back(
            source.relative_path + ":" + std::to_string(line_of(source.text, offset)) + " uses " + needle
          );
        }
        offset += std::string_view {needle}.size();
      }
    }
  }

  EXPECT_TRUE(locale_sensitive.empty()) << [&] {
    std::ostringstream out;
    out << "locale-sensitive decimal parser(s):";
    for (const auto &site : locale_sensitive) {
      out << "\n  " << site;
    }
    return out.str();
  }();
}

TEST(SourceSafetyContracts, GtkCannotChangeTheProtocolNumericLocale) {
  const auto read = [](const fs::path &path) {
    std::ifstream input(path);
    std::ostringstream out;
    out << input.rdbuf();
    return out.str();
  };
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  const auto main = read(root / "src/main.cpp");
  const auto tray = read(root / "src/system_tray.cpp");

  EXPECT_NE(main.find("std::setlocale(LC_NUMERIC, \"C\")"), std::string::npos);
  const auto disable = tray.find("gtk_disable_setlocale()");
  const auto initialize = tray.find("tray_init(&tray)");
  ASSERT_NE(disable, std::string::npos);
  ASSERT_NE(initialize, std::string::npos);
  EXPECT_LT(disable, initialize);
}

TEST(SourceSafetyContracts, GamescopePreviewConsumesBestEffortRepaintResult) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/confighttp.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto text = contents.str();
  const auto command = text.find("gamescopectl debug_force_repaint");
  ASSERT_NE(command, std::string::npos);
  const auto window_start = command > 300 ? command - 300 : 0;
  const auto window = text.substr(window_start, 700);

  EXPECT_NE(window.find("const int repaint_result = std::system("), std::string::npos);
  EXPECT_NE(window.find("if (repaint_result != 0)"), std::string::npos);
  EXPECT_NE(window.find("BOOST_LOG(debug)"), std::string::npos);
}

TEST(SourceSafetyContracts, DoctorSteamVdfMutationAndUndoAreReleaseReadOnly) {
  const auto read = [](const fs::path &path) {
    std::ifstream input(path);
    std::ostringstream out;
    out << input.rdbuf();
    return out.str();
  };
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  const auto doctor = read(root / "src/doctor_actions.cpp");
  const auto stream = read(root / "src/stream_stats.cpp");

  EXPECT_NE(doctor.find("if (action_id == \"disable_steam_input_xbox\")"), std::string::npos);
  EXPECT_NE(doctor.find("return steam_vdf_read_only_response()"), std::string::npos);
  EXPECT_EQ(doctor.find("ensure_steam_client_quiescent_for_doctor()"), std::string::npos);
  EXPECT_EQ(doctor.find("rewrite_steam_profile"), std::string::npos);
  EXPECT_EQ(doctor.find("action_kind_e::disable_steam_input_xbox"), std::string::npos);

  const auto builder = stream.find("nlohmann::json doctor_safe_action(");
  const auto branch = stream.find("else if (primary_issue == \"steam_input_conflict\")", builder);
  const auto branch_end = stream.find("} else if", branch + 1);
  ASSERT_NE(builder, std::string::npos);
  ASSERT_NE(branch, std::string::npos);
  ASSERT_NE(branch_end, std::string::npos);
  const auto action = stream.substr(branch, branch_end - branch);
  EXPECT_NE(action.find("id = \"none\""), std::string::npos);
  EXPECT_NE(action.find("kind = \"manual_guidance\""), std::string::npos);
  EXPECT_EQ(action.find("disable_steam_input_xbox"), std::string::npos);
}

TEST(SourceSafetyContracts, UbuntuSnapshotInstallsMayDowngradeRunnerPackages) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / ".github/workflows/build.yml");
  ASSERT_TRUE(input.good());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto workflow = contents.str();
  ASSERT_FALSE(workflow.empty());

  const auto count_exact = [](std::string_view haystack, std::string_view needle) {
    std::size_t count = 0;
    for (std::size_t offset = 0;
         (offset = haystack.find(needle, offset)) != std::string_view::npos;
         offset += needle.size()) {
      ++count;
    }
    return count;
  };

  constexpr std::string_view unprotected_snapshot_install = R"(sudo apt-get "${apt_options[@]}" install -y \)";
  constexpr std::string_view protected_snapshot_install = R"(sudo apt-get "${apt_options[@]}" --no-download install -y --allow-downgrades "${snapshot_packages[@]}")";

  constexpr std::string_view curl_snapshot_lookup = "madison libcurl4-openssl-dev";
  constexpr std::string_view curl_runtime_pin = R"("libcurl4t64=$curl_snapshot_version")";
  constexpr std::string_view curl_dev_pin = R"("libcurl4-openssl-dev=$curl_snapshot_version")";

  EXPECT_EQ(count_exact(workflow, unprotected_snapshot_install), 0u);
  EXPECT_EQ(count_exact(workflow, R"(sudo apt-get "${apt_options[@]}" --no-download install -y "${snapshot_packages[@]}")"), 0u);
  EXPECT_EQ(count_exact(workflow, protected_snapshot_install), 2u);
  EXPECT_EQ(count_exact(workflow, curl_snapshot_lookup), 2u);
  EXPECT_EQ(count_exact(workflow, curl_runtime_pin), 2u);
  EXPECT_EQ(count_exact(workflow, curl_dev_pin), 2u);
}

TEST(SourceSafetyContracts, LaunchAsSelectionPrecedesCaptureReevaluationAndRestoresHostState) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto execute = source.find("int proc_t::execute_impl(");
  const auto terminate = source.find("void proc_t::terminate_impl(", execute);
  ASSERT_NE(execute, std::string::npos);
  ASSERT_NE(terminate, std::string::npos);
  const auto launch = source.substr(execute, terminate - execute);

  const auto derive = launch.find("resolve_launch_selection_for_app(");
  const auto apply = launch.find("stream_display_policy::apply_selection(session_mode");
  const auto reevaluate = launch.find("platf::reevaluate_capture_sources()", apply);
  ASSERT_NE(derive, std::string::npos);
  ASSERT_NE(apply, std::string::npos);
  ASSERT_NE(reevaluate, std::string::npos);
  EXPECT_LT(derive, apply);
  EXPECT_LT(apply, reevaluate);
  const auto gate_start = launch.find("Resolve and apply the exact topology before installing a new process");
  const auto generation = launch.find("++_session_generation;", gate_start);
  ASSERT_NE(gate_start, std::string::npos);
  ASSERT_NE(generation, std::string::npos);
  const auto gate = launch.substr(gate_start, generation - gate_start);
  EXPECT_EQ(gate.find("app.virtual_display"), std::string::npos)
    << "Linux Launch as reads the pin, without restoring a legacy app preference";
  EXPECT_NE(launch.find("launch_session->user_locked_virtual_display", derive), std::string::npos);
  EXPECT_EQ(
    launch.find("!(launch_session && launch_session->mirror_desktop)", derive),
    std::string::npos
  ) << "derived desktop_display must actually be applied for mirror sessions";

  const auto terminate_end = source.find("bool proc_t::reload_configuration_from_file", terminate);
  ASSERT_NE(terminate_end, std::string::npos);
  const auto teardown = source.substr(terminate, terminate_end - terminate);
  EXPECT_NE(teardown.find("linux_display.stream_mode = initial_stream_mode"), std::string::npos);
  EXPECT_NE(teardown.find("config::video.capture = initial_capture"), std::string::npos);
}

TEST(SourceSafetyContracts, ASessionDisplayOverrideNeverBecomesTheAdvertisedHostDefault) {
  // A session override rewrites config::video.linux_display and the capture
  // backend in place, and a paused session holds that rewrite for its whole
  // resume window. Every site that arms the override has to publish the host
  // policy it displaced, and teardown has to retire it, or the host recommends
  // one client's topology to the next.
  std::ifstream process_input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  ASSERT_TRUE(process_input.is_open());
  std::ostringstream process_contents;
  process_contents << process_input.rdbuf();
  const auto process_source = process_contents.str();

  const auto armed = [&process_source]() {
    size_t count = 0;
    for (size_t at = process_source.find("initial_linux_display_saved = true");
         at != std::string::npos;
         at = process_source.find("initial_linux_display_saved = true", at + 1)) {
      ++count;
    }
    return count;
  }();
  const auto published = [&process_source]() {
    size_t count = 0;
    for (size_t at = process_source.find("remember_host_display_default(*this)");
         at != std::string::npos;
         at = process_source.find("remember_host_display_default(*this)", at + 1)) {
      ++count;
    }
    return count;
  }();
  EXPECT_EQ(published, armed)
    << "every site that arms a session display override must publish the host default it displaced";
  EXPECT_NE(process_source.find("stream_display_policy::forget_host_default()"), std::string::npos)
    << "teardown must retire the published host default";

  // The advice surfaces must read the host policy, not the live config.
  std::ifstream nvhttp_input(fs::path {POLARIS_SOURCE_DIR} / "src/nvhttp.cpp");
  ASSERT_TRUE(nvhttp_input.is_open());
  std::ostringstream nvhttp_contents;
  nvhttp_contents << nvhttp_input.rdbuf();
  const auto nvhttp_source = nvhttp_contents.str();

  const auto prefers = nvhttp_source.find("bool host_prefers_headless()");
  ASSERT_NE(prefers, std::string::npos);
  const auto prefers_end = nvhttp_source.find('}', nvhttp_source.find("#endif", prefers));
  ASSERT_NE(prefers_end, std::string::npos);
  const auto prefers_body = nvhttp_source.substr(prefers, prefers_end - prefers);
  EXPECT_NE(prefers_body.find("host_default"), std::string::npos)
    << "the launch-mode recommendation must answer from the host default";
  EXPECT_EQ(prefers_body.find("resolve_current"), std::string::npos)
    << "resolve_current reads the session-mutated config";

  // And the backend substitution that discards a configured capture must say so.
  std::ifstream policy_input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/stream_display_policy.cpp");
  ASSERT_TRUE(policy_input.is_open());
  std::ostringstream policy_contents;
  policy_contents << policy_input.rdbuf();
  const auto policy_source = policy_contents.str();

  const auto normalize = policy_source.find("void normalize_host_virtual_display_state_for_backend(");
  ASSERT_NE(normalize, std::string::npos);
  const auto normalize_end = policy_source.find("\n  }", normalize);
  ASSERT_NE(normalize_end, std::string::npos);
  const auto normalize_body = policy_source.substr(normalize, normalize_end - normalize);
  EXPECT_NE(normalize_body.find("previous_capture"), std::string::npos);
  EXPECT_NE(normalize_body.find("BOOST_LOG"), std::string::npos)
    << "silently replacing an operator's capture backend is what made this bug invisible";
}

TEST(SourceSafetyContracts, RefusingToKeepPrivateStateSaysWhichDirectoryAndWhy) {
  // Everything downstream of this rejection reports only that a write did not
  // commit, which sends people looking at the file they were saving instead of
  // at the directory that refused it. One sudo run is enough to cause it, and
  // for one release the failure had no log line at all.
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/private_state_file.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto guard = source.find("bool secure_directory_descriptor(");
  ASSERT_NE(guard, std::string::npos);
  EXPECT_NE(source.find("directory_refusal_t *refusal", guard), std::string::npos)
    << "the guard must report why it refused and which remedy applies, not just that it did; "
       "the two faults it detects are fixed by different commands";

  EXPECT_NE(source.find("Refusing to keep private state in ["), std::string::npos)
    << "the rejection must name the directory it refused";
  EXPECT_NE(source.find("owner uid "), std::string::npos)
    << "the rejection must name the owner and the mode, which is what is wrong";
  EXPECT_NE(source.find("without sudo"), std::string::npos)
    << "a directory owned by another user must still point at running without sudo";
  EXPECT_NE(source.find("chmod 700 "), std::string::npos)
    << "a group-writable directory is fixed by chmod, not chown; offering only chown sent a "
       "reporter on discussion #637 looking for an ownership problem they did not have";
  // Which directory the message names is pinned behaviourally by
  // PrivateStateFileTest.RefusalNamesTheDirectoryThatFailedAndItsOwnRemedy,
  // because naming the state file's parent instead of the refused component is
  // exactly the defect that shipped.
  EXPECT_EQ(source.find("path_.parent_path().string() << \"] because\""), std::string::npos)
    << "the refused directory is the one the walk stopped on, not the state file's parent";
}

TEST(SourceSafetyContracts, EveryLaunchTopologyResolverUsesTheSameAppAwareWrapper) {
  const auto read = [](const char *relative) {
    std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / relative);
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
  };
  const auto process = read("src/process.cpp");
  const auto nvhttp = read("src/nvhttp.cpp");
  const auto start = process.find("launch_selection_t resolve_launch_selection_for_app(");
  const auto end = process.find("void apply_app_display_semantics(", start);
  ASSERT_NE(start, std::string::npos);
  ASSERT_NE(end, std::string::npos);
  const auto wrapper = process.substr(start, end - start);
  const auto followed = wrapper.find("host_default_launch_selection(");
  const auto refused = wrapper.find("refuse_app_launch_as_before_launch(");
  const auto pinned = wrapper.find("return {pin.selection, true, 0};");
  ASSERT_NE(followed, std::string::npos);
  ASSERT_NE(refused, std::string::npos);
  ASSERT_NE(pinned, std::string::npos);
  EXPECT_LT(refused, followed);
  EXPECT_LT(pinned, followed) << "fixed pins bypass the Host default resolver";
  EXPECT_NE(wrapper.find(".host_provides_private_display = stream_display_policy::host_default_provides_private_display()"), std::string::npos);
  EXPECT_EQ(process.find("host_default_launch_selection(", start + followed + 1), std::string::npos)
    << "the process wrapper is the only caller of the Host default resolver";
  EXPECT_EQ(nvhttp.find("host_default_launch_selection("), std::string::npos);
  EXPECT_NE(nvhttp.find("proc::resolve_launch_selection_for_app("), std::string::npos);
  EXPECT_EQ(process.find("effective_session_selection_for_launch("), std::string::npos);
  EXPECT_EQ(nvhttp.find("effective_session_selection_for_launch("), std::string::npos);
}

TEST(SourceSafetyContracts, LinuxVirtualDisplayCreationUsesOnlyTheEffectiveMode) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto decision = source.find("const bool should_use_linux_virtual_display");
  const auto launch = source.find("if (", decision);
  ASSERT_NE(decision, std::string::npos);
  ASSERT_NE(launch, std::string::npos);
  const auto body = source.substr(decision, launch - decision);

  EXPECT_NE(body.find("display_policy.use_host_virtual_display"), std::string::npos);
  EXPECT_EQ(body.find("launch_session->virtual_display"), std::string::npos);
  EXPECT_EQ(body.find("_app.virtual_display"), std::string::npos);
}

TEST(SourceSafetyContracts, VirtualDisplayCreatedNameSurvivesMappingFailureBeforeCapture) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto created = source.find("Virtual Display created: ");
  const auto terminate = source.find("void proc_t::terminate_impl(", created);
  ASSERT_NE(created, std::string::npos);
  ASSERT_NE(terminate, std::string::npos);
  const auto launch = source.substr(created, terminate - created);

  const auto map = launch.find("display_device::map_display_name(this->display_name)");
  const auto preserve = launch.find("capture_output_name_for_virtual_display(", map);
  ASSERT_NE(map, std::string::npos);
  ASSERT_NE(preserve, std::string::npos);
  EXPECT_LT(map, preserve);
  EXPECT_NE(launch.find("this->display_name", preserve), std::string::npos);
}

TEST(SourceSafetyContracts, ExactDisplayCaptureCannotFallBackDuringInitOrReinit) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/video.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto initial = source.find("const auto active_generation = capture_ctxs.front().config.capture_generation;");
  const auto initial_end = source.find("display_wp = disp", initial);
  ASSERT_NE(initial, std::string::npos);
  ASSERT_NE(initial_end, std::string::npos);
  const auto initial_body = source.substr(initial, initial_end - initial);
  const auto initial_policy = initial_body.find("capture_fallback_allowed(");
  const auto initial_reject = initial_body.find("return;", initial_policy);
  const auto initial_refresh = initial_body.find("refresh_displays(");
  ASSERT_NE(initial_policy, std::string::npos);
  ASSERT_NE(initial_reject, std::string::npos);
  ASSERT_NE(initial_refresh, std::string::npos);
  EXPECT_LT(initial_policy, initial_reject);
  EXPECT_LT(initial_reject, initial_refresh);

  const auto reinit = source.find("while (capture_ctx_queue->running())", initial_end);
  const auto reinit_end = source.find("display_wp = disp", reinit);
  ASSERT_NE(reinit, std::string::npos);
  ASSERT_NE(reinit_end, std::string::npos);
  const auto reinit_body = source.substr(reinit, reinit_end - reinit);
  const auto exact_branch = reinit_body.find("if (!exact_display_name.empty())");
  const auto exact_reset = reinit_body.find("reset_display(", exact_branch);
  const auto identity = reinit_body.find("exact_display_name", exact_reset);
  const auto reinit_reject = reinit_body.find("return;", identity);
  const auto fallback_refresh = reinit_body.find("refresh_displays(", reinit_reject);
  ASSERT_NE(exact_branch, std::string::npos);
  ASSERT_NE(exact_reset, std::string::npos);
  ASSERT_NE(identity, std::string::npos);
  ASSERT_NE(reinit_reject, std::string::npos);
  ASSERT_NE(fallback_refresh, std::string::npos);
  EXPECT_LT(exact_branch, exact_reset);
  EXPECT_LT(exact_reset, identity);
  EXPECT_LT(identity, reinit_reject);
  EXPECT_LT(reinit_reject, fallback_refresh);

  const auto generic_refresh = source.find(
    "void refresh_displays(\n    platf::mem_type_e dev_type"
  );
  const auto capture_thread = source.find("void captureThread(", generic_refresh);
  ASSERT_NE(generic_refresh, std::string::npos);
  ASSERT_NE(capture_thread, std::string::npos);
  const auto wrapper = source.substr(generic_refresh, capture_thread - generic_refresh);
  EXPECT_NE(wrapper.find("if (!refresh_displays("), std::string::npos);
  EXPECT_NE(
    wrapper.find("current_display_index = -1"),
    std::string::npos
  );
}

TEST(SourceSafetyContracts, ExactOutputProvenanceLivesInLaunchAndCaptureGenerations) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/video.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  std::ifstream process_input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  std::ifstream process_header_input(fs::path {POLARIS_SOURCE_DIR} / "src/process.h");
  ASSERT_TRUE(process_input.is_open());
  ASSERT_TRUE(process_header_input.is_open());
  std::ostringstream process_contents;
  std::ostringstream process_header_contents;
  process_contents << process_input.rdbuf();
  process_header_contents << process_header_input.rdbuf();
  const auto process_source = process_contents.str();
  const auto process_header = process_header_contents.str();

  EXPECT_NE(process_header.find("capture_generation::identity_t capture_generation;"), std::string::npos);
  EXPECT_EQ(process_header.find("std::string exact_display_name;"), std::string::npos);
  const auto first_publish = process_source.find("this->capture_generation.exact_display_name = this->display_name;");
  const auto second_publish = process_source.find(
    "this->capture_generation.exact_display_name = this->display_name;",
    first_publish + 1
  );
  const auto clear = process_source.find("capture_generation = {};", second_publish);
  ASSERT_NE(first_publish, std::string::npos);
  ASSERT_NE(second_publish, std::string::npos);
  ASSERT_NE(clear, std::string::npos);

  const auto sync_ctx = source.find("struct sync_session_ctx_t");
  const auto sync_ctx_end = source.find("};", sync_ctx);
  const auto async_ctx = source.find("struct capture_ctx_t");
  const auto async_ctx_end = source.find("};", async_ctx);
  ASSERT_NE(sync_ctx, std::string::npos);
  ASSERT_NE(sync_ctx_end, std::string::npos);
  ASSERT_NE(async_ctx, std::string::npos);
  ASSERT_NE(async_ctx_end, std::string::npos);
  EXPECT_NE(source.substr(sync_ctx, sync_ctx_end - sync_ctx).find("config_t config;"), std::string::npos);
  EXPECT_NE(source.substr(async_ctx, async_ctx_end - async_ctx).find("config_t config;"), std::string::npos);
  EXPECT_EQ(source.substr(sync_ctx, sync_ctx_end - sync_ctx).find("std::string exact_display_name;"), std::string::npos);
  EXPECT_EQ(source.substr(async_ctx, async_ctx_end - async_ctx).find("std::string exact_display_name;"), std::string::npos);
  const auto capture_admission = source.find(
    "config.capture_generation = proc::proc.capture_generation;"
  );
  const auto async_entry = source.find("void capture_async(");
  const auto async_publish = source.find("ref->capture_ctx_queue->raise(capture_ctx_t", async_entry);
  const auto async_provenance = source.find("config,", async_publish);
  const auto async_publish_end = source.find("});", async_publish);
  const auto async_call = source.find("capture_async(", capture_admission);
  const auto async_call_provenance = source.find("config,", async_call);
  const auto async_call_end = source.find(");", async_call);
  const auto sync_publish = source.find("ref->encode_session_ctx_queue.raise(sync_session_ctx_t", capture_admission);
  const auto sync_provenance = source.find("config,", sync_publish);
  const auto sync_publish_end = source.find("});", sync_publish);
  ASSERT_NE(capture_admission, std::string::npos);
  ASSERT_NE(async_entry, std::string::npos);
  ASSERT_NE(async_publish, std::string::npos);
  ASSERT_NE(async_provenance, std::string::npos);
  ASSERT_NE(async_publish_end, std::string::npos);
  ASSERT_NE(async_call, std::string::npos);
  ASSERT_NE(async_call_provenance, std::string::npos);
  ASSERT_NE(async_call_end, std::string::npos);
  ASSERT_NE(sync_publish, std::string::npos);
  ASSERT_NE(sync_provenance, std::string::npos);
  ASSERT_NE(sync_publish_end, std::string::npos);
  EXPECT_LT(async_provenance, async_publish_end);
  EXPECT_LT(async_call_provenance, async_call_end);
  EXPECT_LT(sync_provenance, sync_publish_end);

  const auto async_begin = source.find("void captureThread(");
  const auto sync_begin = source.find("encode_e encode_run_sync(", async_begin);
  const auto sync_end = source.find("void captureThreadSync()", sync_begin);
  ASSERT_NE(async_begin, std::string::npos);
  ASSERT_NE(sync_begin, std::string::npos);
  ASSERT_NE(sync_end, std::string::npos);

  const auto async_body = source.substr(async_begin, sync_begin - async_begin);
  const auto async_exact = async_body.find("const auto active_generation = capture_ctxs.front().config.capture_generation;");
  const auto async_policy = async_body.find("display_switch_allowed_for_exact_capture(exact_display_name)");
  const auto async_reinit_loop = async_body.find("while (capture_ctx_queue->running())", async_policy);
  const auto async_exact_reopen = async_body.find("if (!exact_display_name.empty())", async_reinit_loop);
  const auto async_reset = async_body.find("reset_display(", async_exact_reopen);
  const auto async_identity = async_body.find("exact_display_name", async_reset);
  const auto async_generic_refresh = async_body.find("refresh_displays(", async_identity);
  ASSERT_NE(async_exact, std::string::npos);
  ASSERT_NE(async_policy, std::string::npos);
  ASSERT_NE(async_reinit_loop, std::string::npos);
  ASSERT_NE(async_exact_reopen, std::string::npos);
  ASSERT_NE(async_reset, std::string::npos);
  ASSERT_NE(async_identity, std::string::npos);
  ASSERT_NE(async_generic_refresh, std::string::npos);
  EXPECT_LT(async_exact, async_policy);
  EXPECT_LT(async_exact_reopen, async_reset);
  EXPECT_LT(async_reset, async_identity);
  EXPECT_LT(async_identity, async_generic_refresh);
  EXPECT_EQ(
    async_body.find("const auto exact_display_name = proc::proc.display_name"),
    std::string::npos
  );
  EXPECT_EQ(
    async_body.find("const auto exact_display_name = proc::proc.exact_display_name"),
    std::string::npos
  );
  EXPECT_EQ(
    async_body.find("!switch_display_event->peek() && !exact_display_name.empty()"),
    std::string::npos
  );

  const auto sync_body = source.substr(sync_begin, sync_end - sync_begin);
  const auto sync_exact = sync_body.find("const auto active_generation = synced_session_ctxs.front()->config.capture_generation;");
  const auto sync_exact_branch = sync_body.find("if (!exact_display_name.empty())", sync_exact);
  const auto sync_reset = sync_body.find("reset_display(", sync_exact_branch);
  const auto sync_identity = sync_body.find("exact_display_name", sync_reset);
  const auto sync_generic_refresh = sync_body.find("refresh_displays(", sync_identity);
  const auto sync_policy = sync_body.find("display_switch_allowed_for_exact_capture(exact_display_name)");
  ASSERT_NE(sync_exact, std::string::npos);
  ASSERT_NE(sync_exact_branch, std::string::npos);
  ASSERT_NE(sync_reset, std::string::npos);
  ASSERT_NE(sync_identity, std::string::npos);
  ASSERT_NE(sync_generic_refresh, std::string::npos);
  ASSERT_NE(sync_policy, std::string::npos);
  EXPECT_LT(sync_exact_branch, sync_reset);
  EXPECT_LT(sync_reset, sync_identity);
  EXPECT_LT(sync_identity, sync_generic_refresh);
  EXPECT_EQ(
    sync_body.find("const auto exact_display_name = proc::proc.display_name"),
    std::string::npos
  );
  EXPECT_EQ(
    sync_body.find("const auto exact_display_name = proc::proc.exact_display_name"),
    std::string::npos
  );
}

TEST(SourceSafetyContracts, CaptureGenerationMismatchIsRejectedBeforePublication) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/video.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto async_begin = source.find("void captureThread(");
  const auto sync_begin = source.find("encode_e encode_run_sync(", async_begin);
  const auto sync_end = source.find("void captureThreadSync()", sync_begin);
  ASSERT_NE(async_begin, std::string::npos);
  ASSERT_NE(sync_begin, std::string::npos);
  ASSERT_NE(sync_end, std::string::npos);

  const auto async_body = source.substr(async_begin, sync_begin - async_begin);
  const auto async_match = async_body.find("capture_generations_match(");
  const auto async_reject = async_body.find("incoming_capture_ctx->images->stop()", async_match);
  const auto async_publish = async_body.find("capture_ctxs.emplace_back", async_reject);
  ASSERT_NE(async_match, std::string::npos);
  ASSERT_NE(async_reject, std::string::npos);
  ASSERT_NE(async_publish, std::string::npos);
  EXPECT_LT(async_match, async_reject);
  EXPECT_LT(async_reject, async_publish);

  const auto sync_body = source.substr(sync_begin, sync_end - sync_begin);
  const auto sync_match = sync_body.find("capture_generations_match(");
  const auto sync_reject = sync_body.find("incoming_sync_ctx->join_event->raise(true)", sync_match);
  const auto sync_publish = sync_body.find("synced_session_ctxs.emplace_back", sync_reject);
  ASSERT_NE(sync_match, std::string::npos);
  ASSERT_NE(sync_reject, std::string::npos);
  ASSERT_NE(sync_publish, std::string::npos);
  EXPECT_LT(sync_match, sync_reject);
  EXPECT_LT(sync_reject, sync_publish);
}

TEST(SourceSafetyContracts, CaptureGenerationIdentityIsOwnedFromLaunchThroughVideo) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream identity_in(root / "src/capture_generation.h");
  std::ifstream process_header_in(root / "src/process.h");
  std::ifstream process_in(root / "src/process.cpp");
  std::ifstream video_header_in(root / "src/video.h");
  std::ifstream video_in(root / "src/video.cpp");
  ASSERT_TRUE(identity_in.is_open());
  ASSERT_TRUE(process_header_in.is_open());
  ASSERT_TRUE(process_in.is_open());
  ASSERT_TRUE(video_header_in.is_open());
  ASSERT_TRUE(video_in.is_open());

  std::ostringstream identity_out, process_header_out, process_out, video_header_out, video_out;
  identity_out << identity_in.rdbuf();
  process_header_out << process_header_in.rdbuf();
  process_out << process_in.rdbuf();
  video_header_out << video_header_in.rdbuf();
  video_out << video_in.rdbuf();
  const auto identity = identity_out.str();
  const auto process_header = process_header_out.str();
  const auto process = process_out.str();
  const auto video_header = video_header_out.str();
  const auto video = video_out.str();

  EXPECT_NE(identity.find("struct identity_t"), std::string::npos);
  for (const auto field : {"generation_id", "exact_display_name", "requested_output_name", "stream_mode",
                           "capture_backend", "private_runtime", "private_wayland_socket",
                           "private_runtime_instance_id", "adapter_name",
                           "headless_mode", "use_cage_compositor"}) {
    EXPECT_NE(identity.find(field), std::string::npos) << field;
  }
  EXPECT_NE(process_header.find("capture_generation::identity_t capture_generation;"), std::string::npos);
  EXPECT_EQ(process_header.find("std::string exact_display_name;"), std::string::npos);
  EXPECT_NE(process.find("capture_generation.generation_id = _session_generation;"), std::string::npos);
  EXPECT_NE(process.find("capture_generation = capture_generation::identity_t {"), std::string::npos);
  EXPECT_NE(process.find("capture_generation.private_wayland_socket = private_runtime->wayland_socket()"), std::string::npos);
  EXPECT_NE(process.find("capture_generation.private_runtime_instance_id = _session_instance_id"), std::string::npos);
  EXPECT_NE(video_header.find("capture_generation::identity_t capture_generation;"), std::string::npos);
  EXPECT_NE(video.find("config.capture_generation = proc::proc.capture_generation;"), std::string::npos);
}

TEST(SourceSafetyContracts, PortalSourceSelectionAndPublicationUseOneCaptureGeneration) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream portal_in(root / "src/platform/linux/portal_grab.cpp");
  std::ifstream kwin_header_in(root / "src/platform/linux/kwingrab.h");
  ASSERT_TRUE(portal_in.is_open());
  ASSERT_TRUE(kwin_header_in.is_open());
  std::ostringstream portal_out, kwin_header_out;
  portal_out << portal_in.rdbuf();
  kwin_header_out << kwin_header_in.rdbuf();
  const auto portal = portal_out.str();
  const auto kwin_header = kwin_header_out.str();

  const auto ensure = portal.find("static std::shared_ptr<pipewire_capture::capture_t> ensure_global_capture(");
  const auto display = portal.find("class portal_display_t", ensure);
  ASSERT_NE(ensure, std::string::npos);
  ASSERT_NE(display, std::string::npos);
  const auto ensure_body = portal.substr(ensure, display - ensure);
  EXPECT_NE(ensure_body.find("const capture_generation::identity_t &generation"), std::string::npos);
  EXPECT_NE(ensure_body.find("g_media.generation == generation"), std::string::npos);
  const auto first_publication = ensure_body.find("g_media.generation = generation");
  const auto second_publication = ensure_body.find("g_media.generation = generation", first_publication + 1);
  const auto third_publication = ensure_body.find("g_media.generation = generation", second_publication + 1);
  const auto fourth_publication = ensure_body.find("g_media.generation = generation", third_publication + 1);
  ASSERT_NE(first_publication, std::string::npos);
  ASSERT_NE(second_publication, std::string::npos);
  ASSERT_NE(third_publication, std::string::npos);
  EXPECT_EQ(fourth_publication, std::string::npos);
  EXPECT_NE(
    ensure_body.find("g_media.capture != capture || g_media.generation != generation"),
    std::string::npos
  );
  EXPECT_NE(ensure_body.find("ensure_session_unlocked(generation)"), std::string::npos);
  EXPECT_NE(ensure_body.find("kwingrab::prefer_for_generation(generation)"), std::string::npos);
  EXPECT_NE(ensure_body.find("kwingrab::require_for_generation(generation)"), std::string::npos);
  EXPECT_NE(ensure_body.find("start_output_session(generation.requested_output_name, &kwin_failure)"), std::string::npos);
  for (const auto forbidden : {"config::video.adapter_name", "config::video.output_name",
                               "config::video.capture", "config::video.linux_display"}) {
    EXPECT_EQ(ensure_body.find(forbidden), std::string::npos) << forbidden;
  }

  const auto init = portal.find("init(platf::mem_type_e", display);
  const auto capture = portal.find("capture(const push_captured_image_cb_t", init);
  ASSERT_NE(init, std::string::npos);
  ASSERT_NE(capture, std::string::npos);
  const auto init_body = portal.substr(init, capture - init);
  const auto exact_validation = init_body.find("display_name != generation_.exact_display_name");
  const auto requested_validation = init_body.find("generation_.requested_output_name != generation_.exact_display_name");
  const auto exact_reject = init_body.find("return -1;", requested_validation);
  const auto init_capture = init_body.find("ensure_global_capture(", exact_reject);
  ASSERT_NE(exact_validation, std::string::npos);
  ASSERT_NE(requested_validation, std::string::npos);
  ASSERT_NE(exact_reject, std::string::npos);
  ASSERT_NE(init_capture, std::string::npos);
  EXPECT_LT(exact_validation, requested_validation);
  EXPECT_LT(requested_validation, exact_reject);
  EXPECT_LT(exact_reject, init_capture);
  EXPECT_NE(init_body.find("generation_ = config.capture_generation;"), std::string::npos);
  EXPECT_NE(init_body.find("generation_"), std::string::npos);
  EXPECT_NE(kwin_header.find("prefer_for_generation(const capture_generation::identity_t &generation)"), std::string::npos);
  EXPECT_NE(kwin_header.find("require_for_generation(const capture_generation::identity_t &generation)"), std::string::npos);
}

TEST(SourceSafetyContracts, LinuxBackendDispatchUsesCaptureGenerationAuthority) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/misc.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto planner = source.find("static display_backend_e choose_display_backend(");
  const auto selection = source.find("static display_backend_e selected_display_backend(", planner);
  const auto prepare = source.find("bool prepare_desktop_capture(", selection);
  const auto display = source.find("std::shared_ptr<display_t> display(", prepare);
  const auto display_end = source.find("class linux_deinit_t", display);
  ASSERT_NE(planner, std::string::npos);
  ASSERT_NE(selection, std::string::npos);
  ASSERT_NE(prepare, std::string::npos);
  ASSERT_NE(display, std::string::npos);
  ASSERT_NE(display_end, std::string::npos);
  const auto planner_body = source.substr(planner, display - planner);
  const auto display_body = source.substr(display, display_end - display);
  EXPECT_NE(planner_body.find("exact_output_owned && (requested.empty() || requested == \"auto\")"), std::string::npos);
  EXPECT_NE(planner_body.find("requested == \"wlr\""), std::string::npos);
  EXPECT_NE(planner_body.find("requested == \"portal\""), std::string::npos);
  const auto selection_body = source.substr(selection, prepare - selection);
  const auto requested = selection_body.find("config.capture_generation.capture_backend");
  const auto exact_owned = selection_body.find("config.capture_generation.exact_display_name.empty()", requested);
  const auto choose = selection_body.find("choose_display_backend(", exact_owned);
  const auto dispatch_selection = display_body.find("selected_display_backend(hwdevice_type, config)");
  const auto dispatch = display_body.find("switch (backend)", dispatch_selection);
  ASSERT_NE(requested, std::string::npos);
  ASSERT_NE(exact_owned, std::string::npos);
  ASSERT_NE(choose, std::string::npos);
  ASSERT_NE(dispatch_selection, std::string::npos);
  ASSERT_NE(dispatch, std::string::npos);
  EXPECT_LT(requested, exact_owned);
  EXPECT_LT(exact_owned, choose);
  EXPECT_LT(dispatch_selection, dispatch);
  EXPECT_NE(source.substr(prepare, display - prepare).find("selected_display_backend(hwdevice_type, config)"), std::string::npos);
  EXPECT_EQ(display_body.find("if (sources[source::"), std::string::npos);
}

TEST(SourceSafetyContracts, PortalRejectsForeignBackendBeforeMutationAndUsesPureMode) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream portal_in(root / "src/platform/linux/portal_grab.cpp");
  std::ifstream session_in(root / "src/platform/linux/portal_session.cpp");
  ASSERT_TRUE(portal_in.is_open());
  ASSERT_TRUE(session_in.is_open());
  std::ostringstream portal_out, session_out;
  portal_out << portal_in.rdbuf();
  session_out << session_in.rdbuf();
  const auto portal = portal_out.str();
  const auto session = session_out.str();

  const auto policy = session.find("uint32_t capture_type_for_stream_display(");
  const auto policy_end = session.find("// Helper: call a portal method", policy);
  ASSERT_NE(policy, std::string::npos);
  ASSERT_NE(policy_end, std::string::npos);
  const auto policy_body = session.substr(policy, policy_end - policy);
  EXPECT_NE(policy_body.find("const auto mode = stream_mode;"), std::string::npos);
  EXPECT_EQ(policy_body.find("config::video"), std::string::npos);

  const auto ensure = portal.find("static std::shared_ptr<pipewire_capture::capture_t> ensure_global_capture(");
  const auto transition = portal.find("std::lock_guard transition_lock", ensure);
  const auto ensure_guard = portal.find("portal_capture_backend_allowed(generation.capture_backend)", ensure);
  ASSERT_NE(ensure, std::string::npos);
  ASSERT_NE(transition, std::string::npos);
  ASSERT_NE(ensure_guard, std::string::npos);
  EXPECT_LT(ensure_guard, transition);

  const auto init = portal.find("init(platf::mem_type_e");
  const auto init_guard = portal.find("portal_capture_backend_allowed(generation_.capture_backend)", init);
  const auto exact_guard = portal.find("generation_.exact_display_name.empty()", init_guard);
  ASSERT_NE(init, std::string::npos);
  ASSERT_NE(init_guard, std::string::npos);
  ASSERT_NE(exact_guard, std::string::npos);
  EXPECT_LT(init_guard, exact_guard);
}

TEST(SourceSafetyContracts, SwayVirtualOutputCreationIsRejectedBeforeMutation) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/virtual_display.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto wayland = source.find("namespace wayland_wlr");
  const auto available = source.find("static bool is_available()", wayland);
  const auto create = source.find("static std::optional<vdisplay_t> create(", available);
  ASSERT_NE(wayland, std::string::npos);
  ASSERT_NE(available, std::string::npos);
  ASSERT_NE(create, std::string::npos);
  const auto availability_body = source.substr(available, create - available);
  const auto exact_capability = availability_body.find(
    "wayland_compositor_supports_exact_output_creation(compositor)"
  );
  const auto reject = availability_body.find("return false", exact_capability);
  ASSERT_NE(exact_capability, std::string::npos);
  ASSERT_NE(reject, std::string::npos);
  EXPECT_EQ(source.find("swaymsg -r create_output"), std::string::npos);
}

TEST(SourceSafetyContracts, RequiredKwinVirtualCaptureCannotFallThroughToAnotherOutputOrPortal) {
  std::ifstream kwin_input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/kwingrab.cpp");
  ASSERT_TRUE(kwin_input.is_open());
  std::ostringstream kwin_contents;
  kwin_contents << kwin_input.rdbuf();
  const auto kwin = kwin_contents.str();

  const auto requested = kwin.find("if (!output_name.empty())");
  const auto exact_policy = kwin.find("output_selection_can_fallback(output_name)", requested);
  const auto reject = kwin.find("return -1;", exact_policy);
  const auto configured_fallback = kwin.find("config::video.linux_display.streaming_output", requested);
  const auto first_output_fallback = kwin.find("output = outputs_.begin()->first", reject);
  ASSERT_NE(requested, std::string::npos);
  ASSERT_NE(exact_policy, std::string::npos);
  ASSERT_NE(reject, std::string::npos);
  EXPECT_EQ(configured_fallback, std::string::npos);
  ASSERT_NE(first_output_fallback, std::string::npos);
  EXPECT_LT(exact_policy, reject);
  EXPECT_LT(reject, first_output_fallback);

  std::ifstream portal_input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/portal_grab.cpp");
  ASSERT_TRUE(portal_input.is_open());
  std::ostringstream portal_contents;
  portal_contents << portal_input.rdbuf();
  const auto portal = portal_contents.str();

  const auto compatible = portal.find("const auto compatible");
  const auto identity = portal.find("g_media.generation == generation", compatible);
  const auto reuse = portal.find("return g_media.capture;", identity);
  const auto no_wayland = portal.find("#ifndef POLARIS_BUILD_WAYLAND", reuse);
  const auto no_wayland_mode = portal.find("generation.stream_mode == \"host_virtual_display\"", no_wayland);
  const auto no_wayland_reject = portal.find("return nullptr;", no_wayland_mode);
  const auto wayland_guard = portal.find("#ifdef POLARIS_BUILD_WAYLAND", no_wayland_reject);
  const auto kwin_start = portal.find(
    "kwingrab::start_output_session(generation.requested_output_name, &kwin_failure)",
    wayland_guard
  );
  const auto required = portal.find("kwingrab::require_for_generation(generation)", kwin_start);
  const auto fail_closed = portal.find("return nullptr;", required);
  const auto generic_portal = portal.find("ensure_session_unlocked(generation)", kwin_start);
  ASSERT_NE(compatible, std::string::npos);
  ASSERT_NE(identity, std::string::npos);
  ASSERT_NE(reuse, std::string::npos);
  ASSERT_NE(no_wayland, std::string::npos);
  ASSERT_NE(no_wayland_mode, std::string::npos);
  ASSERT_NE(no_wayland_reject, std::string::npos);
  ASSERT_NE(wayland_guard, std::string::npos);
  ASSERT_NE(kwin_start, std::string::npos);
  ASSERT_NE(required, std::string::npos);
  ASSERT_NE(fail_closed, std::string::npos);
  ASSERT_NE(generic_portal, std::string::npos);
  EXPECT_LT(compatible, identity);
  EXPECT_LT(identity, reuse);
  EXPECT_LT(reuse, no_wayland);
  EXPECT_LT(no_wayland, no_wayland_mode);
  EXPECT_LT(no_wayland_mode, no_wayland_reject);
  EXPECT_LT(no_wayland_reject, wayland_guard);
  EXPECT_LT(wayland_guard, kwin_start);
  EXPECT_LT(required, fail_closed);
  EXPECT_LT(fail_closed, generic_portal);
}

TEST(SourceSafetyContracts, PortalSourceSelectionAndIdentityTransitionOwnOneGeneration) {
  std::ifstream portal_input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/portal_grab.cpp");
  ASSERT_TRUE(portal_input.is_open());
  std::ostringstream portal_contents;
  portal_contents << portal_input.rdbuf();
  const auto portal = portal_contents.str();

  EXPECT_EQ(portal.find("static bool ensure_global_session()"), std::string::npos);
  const auto init = portal.find("if (!cage_configured)");
  const auto init_capture = portal.find("ensure_global_capture(", init);
  ASSERT_NE(init, std::string::npos);
  ASSERT_NE(init_capture, std::string::npos);
  EXPECT_EQ(portal.substr(init, init_capture - init).find("ensure_global_session()"), std::string::npos);

  const auto capture_fallback = portal.find("// Fallback: source-owned portal/KWin capture");
  const auto capture_owner = portal.find("ensure_global_capture(", capture_fallback);
  ASSERT_NE(capture_fallback, std::string::npos);
  ASSERT_NE(capture_owner, std::string::npos);
  EXPECT_EQ(portal.substr(capture_fallback, capture_owner - capture_fallback).find("ensure_global_session()"), std::string::npos);

  const auto transition = portal.find("capture configuration changed");
  const auto retained = portal.find("const bool retain_prepared_portal = g_media.prepared_token &&", transition);
  const auto same_source = portal.find("g_media.generation == generation", retained);
  const auto retired_portal = portal.find("auto retired_portal = retain_prepared_portal ? nullptr : std::move(g_media.portal)", same_source);
  const auto unlock = portal.find("lock.unlock()", transition);
  const auto destroy_portal = portal.find("retired_portal.reset()", unlock);
  const auto relock = portal.find("lock.lock()", destroy_portal);
  ASSERT_NE(transition, std::string::npos);
  ASSERT_NE(retained, std::string::npos);
  ASSERT_NE(same_source, std::string::npos);
  ASSERT_NE(retired_portal, std::string::npos);
  ASSERT_NE(unlock, std::string::npos);
  ASSERT_NE(destroy_portal, std::string::npos);
  ASSERT_NE(relock, std::string::npos);
  EXPECT_LT(retired_portal, unlock);
  EXPECT_LT(unlock, destroy_portal);
  EXPECT_LT(destroy_portal, relock);
}

TEST(SourceSafetyContracts, VirtualDisplayCreationPublishesOnlyProvenOwnedConnectors) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/virtual_display.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto evdi_proof = source.find("if (!evdi_output_name_is_proven(output_name))");
  const auto evdi_disconnect = source.find("fn_disconnect(handle)", evdi_proof);
  const auto evdi_close = source.find("fn_close(handle)", evdi_disconnect);
  const auto evdi_reject = source.find("return std::nullopt;", evdi_close);
  const auto evdi_publish = source.find("vdisplay_t display", evdi_reject);
  ASSERT_NE(evdi_proof, std::string::npos);
  ASSERT_NE(evdi_disconnect, std::string::npos);
  ASSERT_NE(evdi_close, std::string::npos);
  ASSERT_NE(evdi_reject, std::string::npos);
  ASSERT_NE(evdi_publish, std::string::npos);
  EXPECT_LT(evdi_proof, evdi_disconnect);
  EXPECT_LT(evdi_disconnect, evdi_close);
  EXPECT_LT(evdi_close, evdi_reject);
  EXPECT_LT(evdi_reject, evdi_publish);

  const auto wayland = source.find("namespace wayland_wlr");
  const auto create_entry = source.find("static std::optional<vdisplay_t> create(", wayland);
  const auto hyprland = source.find("if (compositor == \"hyprland\")", create_entry);
  const auto requested_name = source.find("std::string candidate = hyprland_output_name_for_pid(", hyprland);
  const auto create = source.find("hyprctl output create headless", requested_name);
  const auto ownership = source.find("hyprland_monitors_contain_output(", create);
  const auto reject = source.find("return std::nullopt;", ownership);
  const auto publish = source.find("display.backend = backend_e::WAYLAND_WLR", reject);
  ASSERT_NE(wayland, std::string::npos);
  ASSERT_NE(create_entry, std::string::npos);
  ASSERT_NE(hyprland, std::string::npos);
  ASSERT_NE(requested_name, std::string::npos);
  ASSERT_NE(create, std::string::npos);
  ASSERT_NE(ownership, std::string::npos);
  ASSERT_NE(reject, std::string::npos);
  ASSERT_NE(publish, std::string::npos);
  EXPECT_LT(requested_name, create);
  EXPECT_LT(create, ownership);
  EXPECT_LT(ownership, reject);
  EXPECT_LT(reject, publish);
  EXPECT_EQ(source.find("swaymsg -r create_output"), std::string::npos);
}

TEST(SourceSafetyContracts, VirtualDisplayCreateSerializesCleanupCreationAndPersistence) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/virtual_display.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  const auto mutex = source.find("static std::mutex creation_mutex");
  const auto cleanup_entry = source.find("bool cleanup_stale()");
  const auto cleanup_end = source.find("#ifdef POLARIS_TESTS", cleanup_entry);
  const auto cleanup_body = source.substr(cleanup_entry, cleanup_end - cleanup_entry);
  const auto cleanup_lock = cleanup_body.find("std::lock_guard creation_lock {creation_mutex}");
  // The scale joined the signature when a created screen stopped assuming it was 1. The order this
  // test guards is what matters: lock, then cleanup, then choose a backend, then persist.
  const auto create = source.find("std::optional<vdisplay_t> create(int width, int height, int fps, double scale)", cleanup_entry);
  const auto create_end = source.find("bool destroy(vdisplay_t &display)", create);
  const auto destroy_lock = source.find("std::lock_guard creation_lock {creation_mutex}", create_end);
  ASSERT_NE(mutex, std::string::npos);
  ASSERT_NE(cleanup_entry, std::string::npos);
  ASSERT_NE(cleanup_end, std::string::npos);
  ASSERT_NE(cleanup_lock, std::string::npos);
  ASSERT_NE(create, std::string::npos);
  ASSERT_NE(create_end, std::string::npos);
  ASSERT_NE(destroy_lock, std::string::npos);
  const auto body = source.substr(create, create_end - create);
  const auto lock = body.find("std::lock_guard creation_lock {creation_mutex}");
  const auto cleanup = body.find("cleanup_stale_unlocked()");
  const auto cleanup_refusal = body.find("if (!cleanup.succeeded)", cleanup);
  const auto backend = body.find("detect_backend()");
  const auto persistence = body.find("record_persisted_display(");
  ASSERT_NE(lock, std::string::npos);
  ASSERT_NE(cleanup, std::string::npos);
  ASSERT_NE(cleanup_refusal, std::string::npos);
  ASSERT_NE(backend, std::string::npos);
  ASSERT_NE(persistence, std::string::npos);
  EXPECT_LT(lock, cleanup);
  EXPECT_LT(cleanup, cleanup_refusal);
  EXPECT_LT(cleanup_refusal, backend);
  EXPECT_LT(cleanup, backend);
  EXPECT_LT(backend, persistence);

  std::ifstream process_input(fs::path {POLARIS_SOURCE_DIR} / "src/process.cpp");
  std::ifstream confighttp_input(fs::path {POLARIS_SOURCE_DIR} / "src/confighttp.cpp");
  ASSERT_TRUE(process_input.is_open());
  ASSERT_TRUE(confighttp_input.is_open());
  std::ostringstream process_contents;
  std::ostringstream confighttp_contents;
  process_contents << process_input.rdbuf();
  confighttp_contents << confighttp_input.rdbuf();
  EXPECT_NE(process_contents.str().find("virtual_display::create("), std::string::npos);
  EXPECT_NE(confighttp_contents.str().find("virtual_display::create("), std::string::npos);
}

TEST(SourceSafetyContracts, VirtualDisplayTeardownKeepsRecoveryUntilExactReadback) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream virtual_display_in(root / "src/platform/linux/virtual_display.cpp");
  std::ifstream process_in(root / "src/process.cpp");
  ASSERT_TRUE(virtual_display_in.is_open());
  ASSERT_TRUE(process_in.is_open());
  std::ostringstream virtual_display_out, process_out;
  virtual_display_out << virtual_display_in.rdbuf();
  process_out << process_in.rdbuf();
  const auto source = virtual_display_out.str();
  const auto process = process_out.str();

  const auto destroy = source.find("static bool destroy_unlocked(vdisplay_t &display)");
  const auto public_destroy = source.find("bool destroy(vdisplay_t &display)", destroy);
  ASSERT_NE(destroy, std::string::npos);
  ASSERT_NE(public_destroy, std::string::npos);
  const auto body = source.substr(destroy, public_destroy - destroy);
  const auto verify = body.find("teardown_is_verified(destroyed, display.active)");
  const auto retain = body.find("persisted recovery record retained", verify);
  const auto forget = body.find("forget_persisted_display(display)", retain);
  ASSERT_NE(verify, std::string::npos);
  ASSERT_NE(retain, std::string::npos);
  ASSERT_NE(forget, std::string::npos);
  EXPECT_LT(verify, retain);
  EXPECT_LT(retain, forget);

  const auto kscreen = source.find("namespace kscreen");
  const auto kscreen_end = source.find("}  // namespace kscreen", kscreen);
  ASSERT_NE(kscreen, std::string::npos);
  ASSERT_NE(kscreen_end, std::string::npos);
  const auto kscreen_body = source.substr(kscreen, kscreen_end - kscreen);
  EXPECT_NE(kscreen_body.find("kscreen-doctor --json"), std::string::npos);
  EXPECT_NE(kscreen_body.find("kscreen_output_before"), std::string::npos);
  EXPECT_NE(kscreen_body.find("kscreen_primary_before"), std::string::npos);
  EXPECT_NE(kscreen_body.find("*output_after == *display.kscreen_output_before"), std::string::npos);
  EXPECT_NE(kscreen_body.find("*primary_after == *display.kscreen_primary_before"), std::string::npos);
  const auto kscreen_record = kscreen_body.find("record_persisted_display(display, 0)");
  const auto kscreen_mutation = kscreen_body.find("platf::run_process_argv(args)", kscreen_record);
  ASSERT_NE(kscreen_record, std::string::npos);
  ASSERT_NE(kscreen_mutation, std::string::npos);
  EXPECT_LT(kscreen_record, kscreen_mutation);

  const auto durable_write = source.find("bool write_persisted_entries(");
  const auto file_sync = source.find("::fsync(fd)", durable_write);
  const auto rename = source.find("fs::rename(temp_path, path", file_sync);
  const auto directory_sync = source.find("sync_parent()", rename);
  ASSERT_NE(durable_write, std::string::npos);
  ASSERT_NE(file_sync, std::string::npos);
  ASSERT_NE(rename, std::string::npos);
  ASSERT_NE(directory_sync, std::string::npos);
  EXPECT_LT(file_sync, rename);
  EXPECT_LT(rename, directory_sync);

  EXPECT_NE(source.find("const auto connected = output_is_connected(display)"), std::string::npos);
  EXPECT_NE(source.find("if (connected && !*connected)"), std::string::npos);
  EXPECT_NE(source.find("if (present && !*present)"), std::string::npos);
  const auto hypr_destroy = source.find("static bool destroy(vdisplay_t &display)", source.find("namespace wayland_wlr"));
  const auto stable_absence = source.find("std::optional<std::chrono::steady_clock::time_point> absent_since", hypr_destroy);
  const auto stable_window = source.find("now - *absent_since >= 500ms", stable_absence);
  const auto mark_inactive = source.find("display.active = false", stable_window);
  ASSERT_NE(hypr_destroy, std::string::npos);
  ASSERT_NE(stable_absence, std::string::npos);
  ASSERT_NE(stable_window, std::string::npos);
  ASSERT_NE(mark_inactive, std::string::npos);
  EXPECT_LT(stable_absence, stable_window);
  EXPECT_LT(stable_window, mark_inactive);

  const auto process_destroy_adapter = process.find("const auto destroy_display = [](virtual_display::vdisplay_t &display) {");
  const auto process_destroy = process.find("return virtual_display::destroy(display);", process_destroy_adapter);
  const auto process_verified_destroy = process.find("if (destroy_display(*linux_vdisplay)) {", process_destroy);
  const auto process_reset = process.find("linux_vdisplay.reset()", process_verified_destroy);
  ASSERT_NE(process_destroy_adapter, std::string::npos);
  ASSERT_NE(process_destroy, std::string::npos);
  ASSERT_NE(process_verified_destroy, std::string::npos);
  ASSERT_NE(process_reset, std::string::npos);
  EXPECT_LT(process_destroy_adapter, process_destroy);
  EXPECT_LT(process_destroy, process_verified_destroy);
  EXPECT_LT(process_verified_destroy, process_reset);
  EXPECT_EQ(
    process.find("if (destroy_display(*linux_vdisplay)) {\n        linux_vdisplay.reset();", process_destroy),
    process_verified_destroy
  );
}

TEST(SourceSafetyContracts, MirrorKeyboardIsPreparedBeforeControlCanAcceptTheFirstPacket) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream file(root / "src/stream.cpp");
  std::ostringstream buffer;
  buffer << file.rdbuf();
  const auto stream = buffer.str();
  const auto start = stream.find("int start(session_t &session, const std::string &addr_string)");
  const auto selected = stream.find("session.multiseat_input_selection_closed = true", start);
  const auto eligible = stream.find("if (has_mirror_keyboard(session))", selected);
  const auto prepare = stream.find("input::prepare_x11_mirror_keyboard()", eligible);
  const auto accept = stream.find("control_server.register_session(session)", start);
  ASSERT_NE(accept, std::string::npos);
  EXPECT_LT(prepare, accept);
}

TEST(SourceSafetyContracts, AWatcherHoldsNoControllerOfItsOwn) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream stream_in(root / "src/stream.cpp");
  std::ifstream input_in(root / "src/input.cpp");
  ASSERT_TRUE(stream_in.is_open());
  ASSERT_TRUE(input_in.is_open());
  std::ostringstream stream_out, input_out;
  stream_out << stream_in.rdbuf();
  input_out << input_in.rdbuf();
  const auto stream = stream_out.str();
  const auto input = input_out.str();

  // A watch-only session used to create controller 0 like the player's, so the host had a
  // second pad nobody held, and a couch co-op game counted it as player 2.
  const auto rule = stream.find("bool has_controllers(const session_t &session) {");
  ASSERT_NE(rule, std::string::npos);
  EXPECT_NE(
    stream.find("return !session.watch_only && !!(session.permission & crypto::PERM::input_controller);", rule),
    std::string::npos
  );
  std::size_t allocs = 0;
  for (auto at = stream.find("input::alloc("); at != std::string::npos; at = stream.find("input::alloc(", at + 1)) {
    ++allocs;
    EXPECT_EQ(stream.compare(at, 52, "input::alloc(session.mail, has_controllers(session),"), 0);
  }
  EXPECT_EQ(allocs, 2U);

  const auto alloc = input.find("std::shared_ptr<input_t> alloc(safe::mail_t mail, bool controllers,");
  ASSERT_NE(alloc, std::string::npos);
  const auto guard = input.find("if (controllers) {\n      task_pool.push([input, adopted_preallocated_gamepad]()", alloc);
  const auto startup_pad = input.find("ensure_gamepad_allocated(input, 0, {}, \"session startup\")", alloc);
  ASSERT_NE(guard, std::string::npos);
  ASSERT_NE(startup_pad, std::string::npos);
  EXPECT_LT(guard, startup_pad);
}

TEST(SourceSafetyContracts, KwinVirtualScreenIsProvenPlacedAndHeldSafely) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream backend_in(root / "src/platform/linux/virtual_display.cpp");
  std::ifstream wayland_in(root / "src/platform/linux/kwin_virtual_output.cpp");
  ASSERT_TRUE(backend_in.is_open());
  ASSERT_TRUE(wayland_in.is_open());
  std::ostringstream backend_out, wayland_out;
  backend_out << backend_in.rdbuf();
  wayland_out << wayland_in.rdbuf();
  const auto backend = backend_out.str();
  const auto wayland = wayland_out.str();

  // The backend sits after the kscreen namespace, whose own contracts find the first one.
  const auto kscreen_end = backend.find("}  // namespace kscreen");
  const auto kwin = backend.find("namespace kwin_vo");
  const auto kwin_end = backend.find("}  // namespace kwin_vo", kwin);
  ASSERT_NE(kscreen_end, std::string::npos);
  ASSERT_NE(kwin, std::string::npos);
  ASSERT_NE(kwin_end, std::string::npos);
  EXPECT_LT(kscreen_end, kwin);
  const auto body = backend.substr(kwin, kwin_end - kwin);

  // KWin can rank the new screen anywhere the moment it exists, so the ranking
  // to keep is read first.
  const auto create = body.find("static std::optional<vdisplay_t> create(");
  const auto before = body.find("kscreen_layout_from_json(layout_before_json)", create);
  const auto request = body.find("kwin_virtual_output::create(", create);
  ASSERT_NE(before, std::string::npos);
  ASSERT_NE(request, std::string::npos);
  EXPECT_LT(before, request);
  // No recovery record: the screen dies with the connection, so a record could
  // only outlive it, and an older Polaris refuses a state file naming a backend
  // it does not know.
  EXPECT_EQ(body.find("record_persisted_display("), std::string::npos);
  const auto publish = backend.find("const auto publish = [&]");
  const auto skip = backend.find("display->backend == backend_e::KWIN_VIRTUAL_OUTPUT", publish);
  const auto record = backend.find("record_persisted_display(*display)", publish);
  ASSERT_NE(skip, std::string::npos);
  ASSERT_NE(record, std::string::npos);
  EXPECT_LT(skip, record);
  // kscreen-doctor runs from an argv, never through a shell with an output name in it.
  EXPECT_NE(body.find("platf::run_process_argv(args)"), std::string::npos);
  EXPECT_EQ(body.find("std::system"), std::string::npos);
  EXPECT_EQ(body.find("exec_cmd_rc("), std::string::npos);

  // The screen is ranked after every other one, first thing and again with the
  // placement, since a custom mode can reorder the ranking, and the result is
  // checked. Windows are moved onto it instead, after it is placed, and stop
  // being moved before it is released.
  const auto place_body = body.find("static void place(");
  const auto rank_first = body.find("run_kscreen(ranking)", place_body);
  const auto custom_mode = body.find("kwin_custom_mode_args(", place_body);
  const auto rank_last = body.find("args.insert(args.end(), ranking.begin(), ranking.end());", place_body);
  const auto ranking_check = body.find("kwin_ranking_matches(*placed, layout_before, name)", place_body);
  ASSERT_NE(place_body, std::string::npos);
  ASSERT_NE(rank_first, std::string::npos);
  ASSERT_NE(custom_mode, std::string::npos);
  ASSERT_NE(rank_last, std::string::npos);
  ASSERT_NE(ranking_check, std::string::npos);
  EXPECT_LT(rank_first, custom_mode);
  EXPECT_LT(custom_mode, rank_last);
  EXPECT_LT(rank_last, ranking_check);
  EXPECT_EQ(body.find("kscreen_primary_output("), std::string::npos);
  const auto place_call = body.find("place(display, *layout_before", create);
  const auto follow = body.find("kwin_virtual_output::follow_windows(", create);
  ASSERT_NE(place_call, std::string::npos);
  ASSERT_NE(follow, std::string::npos);
  EXPECT_LT(place_call, follow);
  const auto destroy_body = body.find("static bool destroy(vdisplay_t &display)");
  const auto stop_following = body.find("kwin_virtual_output::stop_following_windows(display.output_name);\n      if (!kwin_virtual_output::release(", destroy_body);
  ASSERT_NE(destroy_body, std::string::npos);
  EXPECT_NE(stop_following, std::string::npos);

  // The other screens go back where they were before KWin applied its stored
  // layout, in the same kscreen-doctor call that places the new one, and the new
  // one is measured against them as they were: pc-papi's DP-2 moved to 1024,0
  // on every stream when x came from the layout read after KWin had moved it.
  const auto keep_positions = body.find("kwin_keep_positions_args(name, layout_before)", place_body);
  const auto placement = body.find("kwin_placement_args(name, x, display.scale)", place_body);
  ASSERT_NE(keep_positions, std::string::npos);
  ASSERT_NE(placement, std::string::npos);
  EXPECT_LT(custom_mode, keep_positions);
  EXPECT_LT(keep_positions, placement);
  EXPECT_LT(placement, rank_last);
  EXPECT_NE(body.find("const int x = kscreen_right_edge(layout_before, name);", place_body), std::string::npos);
  EXPECT_NE(body.find("kwin_positions_match(*placed, layout_before, name)", place_body), std::string::npos);

  // Touch, pen and the absolute mouse follow the screen once it exists, and stop
  // before it is released, like the windows.
  const auto input_follows = body.find("input_routing::screen_added(output_name);", create);
  ASSERT_NE(input_follows, std::string::npos);
  EXPECT_LT(follow, input_follows);
  EXPECT_NE(
    body.find("input_routing::screen_removed(display.output_name);\n      kwin_virtual_output::stop_following_windows(display.output_name);\n      if (!kwin_virtual_output::release(", destroy_body),
    std::string::npos
  );

  // A name match alone could be someone else's output: the output must also be a new global.
  const auto proof = wayland.find("!globals_before.contains(output->global)");
  const auto held = wayland.find("anchors[expected] = std::move(anchor)");
  ASSERT_NE(proof, std::string::npos);
  ASSERT_NE(held, std::string::npos);
  EXPECT_LT(proof, held);

  // Callbacks run on the reader thread and only set atomics: one that took a lock
  // could deadlock against a teardown that joins that thread.
  const auto callbacks = wayland.find("static void on_closed(");
  const auto callbacks_end = wayland.find("static constexpr zkde_screencast_stream_unstable_v1_listener", callbacks);
  ASSERT_NE(callbacks, std::string::npos);
  ASSERT_NE(callbacks_end, std::string::npos);
  EXPECT_EQ(wayland.substr(callbacks, callbacks_end - callbacks).find("lock_guard"), std::string::npos);
  // The window script: a short write is caught before KWin loads it, only this
  // script is started, KWin must still hold it once it has evaluated it, and the
  // newest screen's script is the only one loaded.
  const auto load_script = wayland.find("bool load_follow_script(");
  const auto write_checked = wayland.find("out.close();\n        if (!out) {", load_script);
  const auto run = wayland.find("\"org.kde.kwin.Script\", \"run\"", load_script);
  const auto kept = wayland.find("if (!follow_script_loaded(plugin)) {", load_script);
  ASSERT_NE(load_script, std::string::npos);
  ASSERT_NE(write_checked, std::string::npos);
  ASSERT_NE(run, std::string::npos);
  ASSERT_NE(kept, std::string::npos);
  EXPECT_LT(write_checked, run);
  EXPECT_LT(run, kept);
  EXPECT_EQ(wayland.find("call_scripting(\"start\""), std::string::npos);
  const auto follow_body = wayland.find("bool follow_windows(const std::string &output_name, std::string &error) {");
  const auto older_unloaded = wayland.find("for (std::size_t i = 0; i + 1 < followed_outputs.size(); ++i) {", follow_body);
  const auto newest_loaded = wayland.find("load_follow_script(output_name, error)", follow_body);
  ASSERT_NE(follow_body, std::string::npos);
  ASSERT_NE(older_unloaded, std::string::npos);
  ASSERT_NE(newest_loaded, std::string::npos);
  // The newest loads first, so a refused script leaves the screen before still following.
  EXPECT_LT(newest_loaded, older_unloaded);

  // The reader stops before the stream it reads is closed from another thread.
  const auto release = wayland.find("bool release(const std::string &output_name");
  const auto stop = wayland.find("anchor->stop_reader();", release);
  const auto close = wayland.find("anchor->close_stream();", release);
  ASSERT_NE(stop, std::string::npos);
  ASSERT_NE(close, std::string::npos);
  EXPECT_LT(stop, close);
}

TEST(SourceSafetyContracts, WlgrabReinitEnumeratesFromImmutableCaptureGeneration) {
  const auto root = fs::path {POLARIS_SOURCE_DIR};
  std::ifstream wlgrab_in(root / "src/platform/linux/wlgrab.cpp");
  std::ifstream linux_misc_in(root / "src/platform/linux/misc.cpp");
  std::ifstream video_in(root / "src/video.cpp");
  ASSERT_TRUE(wlgrab_in.is_open());
  ASSERT_TRUE(linux_misc_in.is_open());
  ASSERT_TRUE(video_in.is_open());
  std::ostringstream wlgrab_out, linux_misc_out, video_out;
  wlgrab_out << wlgrab_in.rdbuf();
  linux_misc_out << linux_misc_in.rdbuf();
  video_out << video_in.rdbuf();
  const auto wlgrab = wlgrab_out.str();
  const auto linux_misc = linux_misc_out.str();
  const auto video = video_out.str();

  EXPECT_NE(wlgrab.find("resolve_generation_policy("), std::string::npos);
  EXPECT_NE(wlgrab.find("private_runtime_matches_generation("), std::string::npos);
  EXPECT_NE(wlgrab.find("wl_display_names_for_generation("), std::string::npos);
  EXPECT_NE(wlgrab.find("Immutable private capture generation cannot enumerate a replacement labwc instance"), std::string::npos);
  EXPECT_NE(linux_misc.find("wl_display_names(generation)"), std::string::npos);
  EXPECT_NE(video.find("platf::display_names(dev_type, *capture_config)"), std::string::npos);
  EXPECT_NE(video.find("&capture_ctxs.front().config"), std::string::npos);
  EXPECT_NE(video.find("&synced_session_ctxs.front()->config"), std::string::npos);
}

TEST(SourceSafetyContracts, WlgrabRequestedOutputSelectionFailsClosed) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/wlgrab.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();
  const auto init = source.find("int init(platf::mem_type_e hwdevice_type");
  const auto next_method = source.find("std::shared_ptr<platf::img_t> alloc_img()", init);
  ASSERT_NE(init, std::string::npos);
  ASSERT_NE(next_method, std::string::npos);
  const auto body = source.substr(init, next_method - init);

  const auto select = body.find("wlgrab_capture_policy::select_monitor_index(");
  const auto reject = body.find("if (!monitor_index)", select);
  const auto refuse = body.find("refusing to capture another output", reject);
  const auto return_failure = body.find("return -1;", reject);
  const auto dereference = body.find("interface.monitors[*monitor_index]", select);
  ASSERT_NE(select, std::string::npos);
  ASSERT_NE(reject, std::string::npos);
  ASSERT_NE(refuse, std::string::npos);
  ASSERT_NE(return_failure, std::string::npos);
  ASSERT_NE(dereference, std::string::npos);
  EXPECT_LT(reject, return_failure);
  EXPECT_LT(return_failure, dereference);
  EXPECT_EQ(body.find("interface.monitors[0].get()"), std::string::npos);
}

TEST(SourceSafetyContracts, ReadlinkResultsAreCheckedBeforeUse) {
  // readlink reports failure as -1. Widening that into a size handed a
  // string_view a length of SIZE_MAX; the other seven call sites all checked.
  std::vector<std::string> unchecked;
  for (const auto &source : all_sources()) {
    std::size_t at = 0;
    while ((at = source.text.find("readlink", at)) != std::string::npos) {
      const auto open = source.text.find('(', at);
      if (open == std::string::npos) {
        break;
      }
      const auto next = at + std::string("readlink").size();
      // Only a real call has its parenthesis immediately after the name, and
      // only prose writes "readlink()" with nothing in it.
      if (source.text.compare(next, 1, "(") != 0 || source.text.compare(next, 2, "()") == 0 ||
          inside_string_literal(source.text, at) || inside_comment(source.text, at)) {
        at = next;
        continue;
      }

      const auto window = source.text.substr(open, 320);
      static const std::regex guard {R"(<\s*0|<=\s*0|>\s*0|!=\s*-1|==\s*-1)"};
      if (!std::regex_search(window, guard)) {
        unchecked.push_back(source.relative_path + ":" + std::to_string(line_of(source.text, at)));
      }
      at = next;
    }
  }

  EXPECT_TRUE(unchecked.empty()) << [&] {
    std::ostringstream out;
    out << "readlink call(s) whose result is not checked nearby:";
    for (const auto &site : unchecked) {
      out << "\n  " << site;
    }
    return out.str();
  }();
}

TEST(SourceSafetyContracts, SessionVideoStatsAreWrittenUnderTheSessionsOwnGeneration) {
  // The last session's codec and encoder are its own only while every writer of a client entry's
  // video stats names the session it writes for. A caller that drops the generation names no
  // session, so it writes no session's entry, and that session's values stop where they were.
  // StreamStatsLastSessionTests holds what a write with no generation does beside a live session.
  const auto read = [](const char *relative) {
    std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / relative);
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
  };
  const auto calls = [](const std::string &source) {
    std::vector<std::string> found;
    for (auto at = source.find("stream_stats::update_video_stats("); at != std::string::npos;
         at = source.find("stream_stats::update_video_stats(", at + 1)) {
      const auto end = source.find(");", at);
      found.push_back(source.substr(at, end == std::string::npos ? std::string::npos : end - at));
    }
    return found;
  };
  const auto video = calls(read("src/video.cpp"));
  const auto stream = calls(read("src/stream.cpp"));
  ASSERT_EQ(video.size(), 1u) << "the periodic writer in each session's encode loop";
  ASSERT_EQ(stream.size(), 2u) << "the two writes as a session starts";
  EXPECT_NE(video.front().find("config.session_generation"), std::string::npos) << video.front();
  for (const auto &call : stream) {
    EXPECT_NE(call.find("session.session_generation"), std::string::npos) << call;
  }
}

TEST(SourceSafetyContracts, CaptureReadoutIsPublishedFromEveryEncodeLoopForEachDisplay) {
  // The capture readout's lifecycle is wiring that the helper tests never run. A session takes its
  // request as it starts, every consuming session publishes from its own encode loop until a
  // write lands, each display it encodes from gets a fresh publication, and dispatch names what it
  // opened. Dropping any of those leaves every helper test green, and every production capture
  // block missing, blank, or stuck on the display before a reinitialization.
  const auto read = [](const char *relative) {
    std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / relative);
    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
  };
  const auto body = [](const std::string &source, std::string_view begin, std::string_view end) {
    const auto first = source.find(begin);
    if (first == std::string::npos) {
      return std::string {};
    }
    const auto last = source.find(end, first + begin.size());
    return last == std::string::npos ? std::string {} : source.substr(first, last - first);
  };
  const auto npos = std::string::npos;
  const auto video = read("src/video.cpp");
  const auto misc = read("src/platform/linux/misc.cpp");
  ASSERT_FALSE(video.empty());
  ASSERT_FALSE(misc.empty());

  // The request is taken as the session starts, before either dispatch hands the config on.
  const auto capture = body(
    video,
    "  void capture(\n    safe::mail_t mail,\n    config_t config,\n    stream_packets::destination_t channel_data,\n    packet_queue_t packets\n  ) {",
    "  enum validate_flag_e"
  );
  ASSERT_FALSE(capture.empty());
  const auto generation = capture.find("config.capture_generation = proc::proc.capture_generation;");
  const auto request = capture.find("config.capture_request = capture_request_for_session(config.capture_generation);");
  const auto dispatch = capture.find("if (encoder_for_session(config).flags & PARALLEL_ENCODING)");
  const auto async_call = capture.find("capture_async(", dispatch);
  const auto sync_queue = capture.find("ref->encode_session_ctx_queue.raise(sync_session_ctx_t", dispatch);
  ASSERT_NE(generation, npos);
  ASSERT_NE(request, npos) << "no session takes its capture request, so every preference reads Autodetect";
  ASSERT_NE(dispatch, npos);
  ASSERT_NE(async_call, npos);
  ASSERT_NE(sync_queue, npos);
  EXPECT_LT(generation, request);
  EXPECT_LT(request, dispatch);

  // The parallel loop builds its publication from the display it was handed, and retries it on
  // every pass before the frame it records.
  const auto encode_run = body(video, "  void encode_run(\n", "  input::touch_port_t make_port(");
  ASSERT_FALSE(encode_run.empty());
  const auto async_publication = encode_run.find("auto capture_backend = capture_backend_publication(config, disp->capture_route);");
  const auto async_loop = encode_run.find("while (true) {", async_publication);
  const auto async_publish = encode_run.find(
    "publish_capture_backend(capture_backend, reported_source, &reported_pyrowave_route);", async_loop
  );
  const auto async_record = encode_run.find("record_capture_source(config, frame, reported_source);", async_publish);
  ASSERT_NE(async_publication, npos);
  ASSERT_NE(async_loop, npos);
  ASSERT_NE(async_publish, npos) << "the parallel loop never retries, so a session registered late never carries capture";
  ASSERT_NE(async_record, npos);

  // capture_async hands each display to a fresh encode_run, through the loop it runs, and keeps no
  // publication of its own, so a display opened again is published again.
  const auto capture_async = body(video, "  void encode_published_displays(", "  capture_preparation_e prepare_capture_for_launch(");
  ASSERT_FALSE(capture_async.empty());
  const auto async_entry = capture_async.find("  void capture_async(");
  ASSERT_NE(async_entry, npos);
  EXPECT_NE(capture_async.find("encode_published_displays(frame_nr, mail, images, config, *ref.get(), channel_data, packets);", async_entry), npos);
  EXPECT_NE(capture_async.find("encode_run("), npos);
  EXPECT_EQ(capture_async.find("capture_backend_publication("), npos);
  EXPECT_EQ(capture_async.find("publish_capture_backend("), npos);

  // Each synchronized session is built with its own publication from the display it encodes from,
  // which it tries at once.
  const auto synced = body(video, "  std::optional<sync_session_t> make_synced_session(", "  encode_e encode_run_sync(");
  ASSERT_FALSE(synced.empty());
  const auto synced_publication = synced.find(
    "encode_session.capture_backend = capture_backend_publication(ctx.config, disp->capture_route);"
  );
  const auto synced_publish = synced.find(
    "publish_capture_backend(encode_session.capture_backend, encode_session.reported_source);",
    synced_publication
  );
  ASSERT_NE(synced_publication, npos);
  ASSERT_NE(synced_publish, npos);

  // The synchronized loop retries each session's publication before it records the frame, and
  // leaves building publications to make_synced_session, which a reinitialization calls again.
  const auto sync = body(video, "  encode_e encode_run_sync(", "  void captureThreadSync()");
  ASSERT_FALSE(sync.empty());
  const auto per_session = sync.find("KITTY_WHILE_LOOP(auto pos = std::begin(synced_sessions)");
  const auto sync_publish = sync.find("publish_capture_backend(pos->capture_backend, pos->reported_source);", per_session);
  const auto sync_record = sync.find("record_capture_source(ctx->config, frame, pos->reported_source);", per_session);
  ASSERT_NE(per_session, npos);
  ASSERT_NE(sync_publish, npos) << "a synced session whose display opened before add_client never retries";
  ASSERT_NE(sync_record, npos);
  EXPECT_LT(sync_publish, sync_record);
  EXPECT_NE(sync.find("make_synced_session(disp, encoder, initial_frame"), npos);
  EXPECT_EQ(sync.find("capture_backend_publication("), npos);

  // A publication never comes from a probe, and a landing starts the loop's frame record over.
  const auto publish = body(video, "  static void publish_capture_backend(", "  struct sync_session_t {");
  ASSERT_FALSE(publish.empty());
  EXPECT_NE(publish.find("encoder_probe_active()"), npos);
  EXPECT_NE(publish.find("reported_source.reset();"), npos);
  EXPECT_NE(publish.find("reported_pyrowave_route->clear();"), npos)
    << "a landing clears the session's PyroWave route, and the loop would never write it again";

  // Every backend dispatch opens returns through named(), which names it from the chosen backend.
  const auto display = body(
    misc,
    "  std::shared_ptr<display_t> display(mem_type_e hwdevice_type",
    "No available capture backend satisfies generation request"
  );
  ASSERT_FALSE(display.empty());
  const auto named = display.find("const auto named = [backend](std::shared_ptr<display_t> opened) {");
  ASSERT_NE(named, npos);
  EXPECT_NE(display.find("name_opened_display(std::move(opened->capture_route), backend)", named), npos);
  for (const std::string opener : {"nvfbc_display(", "wl_display(", "portal_display(", "kms_display(", "x11_display("}) {
    EXPECT_NE(display.find("return named(" + opener), npos) << opener;
    EXPECT_EQ(display.find("return " + opener), npos) << opener << " returns a display nothing named";
  }
}

TEST(SourceSafetyContracts, PortalRouteTravelsWithEveryCaptureToTheDisplayThatOpensIt) {
  // The portal backend names its own route. ensure_global_capture() works it out from how each local
  // node it asked for fared, keeps it beside the capture, and hands it out with the capture on the
  // fresh return and on the reuse, and the display keeps the one it came up on. Only the pure
  // helper that names the route has tests of its own. Drop any of these and the display says
  // nothing, name_capture_route() fills the empty route in as "portal", a value outside the
  // documented vocabulary, with no fallback reason, and every test stays green.
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/platform/linux/portal_grab.cpp");
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto portal = contents.str();
  ASSERT_FALSE(portal.empty());
  const auto npos = std::string::npos;

  const auto ensure_begin = portal.find("  static std::shared_ptr<pipewire_capture::capture_t> ensure_global_capture(");
  const auto ensure_end = portal.find("  static void release_prepared_capture(", ensure_begin);
  ASSERT_NE(ensure_begin, npos);
  ASSERT_NE(ensure_end, npos);
  const auto ensure = portal.substr(ensure_begin, ensure_end - ensure_begin);

  // One route, named once every local node has had its say and before the capture is handed on.
  const std::string naming = "g_media.route = portal_capture_route(gamescope_node, kwin_node);";
  const auto named = ensure.find(naming);
  ASSERT_NE(named, npos) << "the capture keeps no route, so every portal display reads route portal";
  EXPECT_EQ(ensure.find(naming, named + 1), npos);
  for (const std::string outcome : {"gamescope_node = ", "kwin_node = "}) {
    const auto last = ensure.rfind(outcome);
    ASSERT_NE(last, npos) << outcome;
    EXPECT_LT(last, named) << "\"" << outcome << "\" comes after the route was named";
  }
  const auto negotiation = ensure.find("const bool negotiated = wait_for_capture_negotiation(capture);");
  ASSERT_NE(negotiation, npos);
  EXPECT_LT(named, negotiation);

  // Every return that hands out a capture hands out its route on the line before, the reuse of a
  // compatible capture included.
  std::size_t handed_out = 0;
  for (auto at = ensure.find("return g_media.capture;"); at != npos; at = ensure.find("return g_media.capture;", at + 1)) {
    ++handed_out;
    const auto line = ensure.rfind('\n', at);
    ASSERT_NE(line, npos);
    const auto previous = ensure.rfind('\n', line - 1);
    ASSERT_NE(previous, npos);
    const auto before = ensure.substr(previous + 1, line - previous - 1);
    EXPECT_NE(before.find("if (route_out) *route_out = g_media.route;"), npos)
      << "a capture is handed out without its route, after: " << before;
  }
  EXPECT_EQ(handed_out, 2u) << "the reuse of a compatible capture and the capture just started";
  const auto reuse = ensure.find("if (compatible) {");
  ASSERT_NE(reuse, npos);
  const auto reuse_return = ensure.find("return g_media.capture;", reuse);
  const auto reuse_route = ensure.find("if (route_out) *route_out = g_media.route;", reuse);
  ASSERT_NE(reuse_return, npos);
  ASSERT_NE(reuse_route, npos);
  EXPECT_LT(reuse_route, reuse_return) << "a display that reuses the capture reads route portal";

  // The display asks for the route as it initializes and keeps it before it reads the capture.
  const auto asked = portal.find(
    "auto cap = ensure_global_capture(requested_width, requested_height, mem_type, client_dynamic_range, generation_, requested_rate, {}, &route, &failure_);"
  );
  ASSERT_NE(asked, npos) << "initialization no longer asks for the route its capture took";
  const auto declared = portal.rfind("platf::capture_route_t route;", asked);
  ASSERT_NE(declared, npos);
  EXPECT_EQ(portal.substr(declared, asked - declared).find('}'), npos) << "the route asked for is not this call's";
  const auto kept = portal.find("capture_route = std::move(route);", asked);
  const auto read = portal.find("const auto info = cap->frame_info();", asked);
  ASSERT_NE(kept, npos) << "the display drops the route its capture took";
  ASSERT_NE(read, npos);
  EXPECT_LT(kept, read);
}

TEST(SourceSafetyContracts, BothResumeDoorsPropagateTheRecordedLaunchAsRefusal) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/nvhttp.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();
  size_t count = 0;
  for (auto at = source.find("validate_resolved_profile_for_running_app("); at != std::string::npos;
       at = source.find("validate_resolved_profile_for_running_app(", at + 1)) {
    const auto failure = source.find("tree.put(\"root.resume\", 0);", at);
    ASSERT_NE(failure, std::string::npos);
    const auto stopped = source.find("return", failure);
    ASSERT_NE(stopped, std::string::npos);
    const auto reply = source.find("put_launch_refusal(tree, validation_error", failure);
    EXPECT_NE(reply, std::string::npos);
    EXPECT_LT(reply, stopped) << "resume must carry the app pin's code, message and action before returning";
    ++count;
  }
  EXPECT_EQ(count, 2u);
}

TEST(SourceSafetyContracts, BothParsedDoorsUseOwnedAppContextAndResumeRefusesPinsBeforeCapturePreparation) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/nvhttp.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();
  const auto launch = source.find("  void launch(bool &host_audio,");
  const auto resume = source.find("  void resume(bool &host_audio,");
  ASSERT_NE(launch, std::string::npos);
  ASSERT_NE(resume, std::string::npos);
  const auto cancel = source.find("  void cancel(", resume);
  ASSERT_NE(cancel, std::string::npos);
  ASSERT_LT(launch, resume);
  const auto text = std::string_view {source};
  const auto launch_body = text.substr(launch, resume - launch);
  const auto resume_body = text.substr(resume, cancel - resume);
  const auto expect_owned_context = [](std::string_view body, std::string_view declaration) {
    const auto verified = body.find("auto named_cert_p = get_verified_cert(request);");
    const auto profile = body.find("if (handle_profile_launch(");
    const auto owned = body.find(declaration);
    const auto running = body.find("topology_app = proc::proc.running_app_context();");
    const auto parsed = body.find("auto launch_session = make_launch_session(");
    ASSERT_NE(verified, std::string_view::npos);
    ASSERT_NE(profile, std::string_view::npos);
    ASSERT_NE(owned, std::string_view::npos);
    ASSERT_NE(running, std::string_view::npos);
    ASSERT_NE(parsed, std::string_view::npos);
    EXPECT_LT(verified, owned);
    EXPECT_LT(profile, owned);
    EXPECT_LE(owned, running);
    EXPECT_LT(running, parsed);
    const auto parse_end = body.find(';', parsed);
    ASSERT_NE(parse_end, std::string_view::npos);
    EXPECT_NE(body.substr(parsed, parse_end - parsed).find("topology_app ? &*topology_app : nullptr"), std::string_view::npos);
  };
  expect_owned_context(launch_body, "std::optional<proc::ctx_t> topology_app;");
  expect_owned_context(resume_body, "const auto topology_app = proc::proc.running_app_context();");

  const auto resume_guard = resume_body.find("proc::refuse_app_launch_as_before_launch(");
  const auto owner_gate = resume_body.find("!proc::proc.is_session_owner(named_cert_p->uuid)");
  const auto token_gate = resume_body.find("!session_token_matches_request(");
  const auto codec = resume_body.find("if (refuse_declared_codec(*launch_session))");
  const auto capture = resume_body.find("display_device::configure_display(");
  ASSERT_NE(resume_guard, std::string_view::npos);
  ASSERT_NE(owner_gate, std::string_view::npos);
  ASSERT_NE(token_gate, std::string_view::npos);
  ASSERT_NE(codec, std::string_view::npos);
  ASSERT_NE(capture, std::string_view::npos);
  EXPECT_LT(owner_gate, resume_guard);
  EXPECT_LT(token_gate, resume_guard);
  EXPECT_LT(resume_guard, codec);
  EXPECT_LT(resume_guard, capture);
}

TEST(SourceSafetyContracts, LaunchKeyDecodersStayAtOriginalEffectBoundaries) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/nvhttp.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();
  const auto function = source.find("std::shared_ptr<rtsp_stream::launch_session_t> make_launch_session(");
  ASSERT_NE(function, std::string::npos);
  const auto client = source.find("if (named_cert_p->uuid != http::unique_id) {", function);
  ASSERT_NE(client, std::string::npos);
  const auto increment = source.find("launch_session->id = ++session_id_counter;", function);
  ASSERT_NE(increment, std::string::npos);
  EXPECT_LT(increment, client);
  const auto end = source.find("\n    if (profile_worker) {", client);
  ASSERT_NE(end, std::string::npos);
  const auto block = source.substr(client, end - client);
  std::size_t next = 0;
  for (const std::string marker : {
         "const auto rikey = decode_client_rikey(args);",
         "if (rikey.size() != crypto::cipher::key_size) {",
         "Rejecting launch from [",
         "return nullptr;",
         "launch_session->gcm_key.assign(rikey.cbegin(), rikey.cend());",
         "launch_session->host_audio = host_audio;",
         "auto corever = decode_client_corever(args);",
         "if (corever >= 1) {",
         "launch_session->rtsp_cipher = crypto::cipher::gcm_t {",
         "launch_session->rtsp_iv_counter = 0;",
         "launch_session->rtsp_url_scheme =",
         "RAND_bytes(raw_payload, sizeof(raw_payload));",
         "launch_session->av_ping_payload = util::hex_vec(raw_payload);",
         "RAND_bytes((unsigned char *) &launch_session->control_connect_data, sizeof(launch_session->control_connect_data));",
         "launch_session->iv.resize(16);",
         "uint32_t prepend_iv = decode_client_iv_prefix(args);",
         "auto prepend_iv_p = (uint8_t *) &prepend_iv;",
         "std::copy(prepend_iv_p, prepend_iv_p + sizeof(prepend_iv), std::begin(launch_session->iv));"
       }) {
    const auto position = block.find(marker);
    ASSERT_NE(position, std::string::npos) << marker;
    EXPECT_GE(position, next) << marker;
    next = position + marker.size();
  }
}

TEST(SourceSafetyContracts, RtspContentLengthStaysAtThePlaintextPayloadBoundary) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/rtsp.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();
  // The lookup has one owner, the extracted helper the fuzz target also calls.
  EXPECT_EQ(source.find("\"Content-length\"sv"), std::string::npos);
  const auto function = source.find("static void handle_plaintext_payload(");
  ASSERT_NE(function, std::string::npos);
  const auto end = source.find("static void handle_read_plaintext(", function);
  ASSERT_NE(end, std::string::npos);
  const auto block = source.substr(function, end - function);
  std::size_t next = 0;
  for (const std::string marker : {
         "auto end = socket->begin + bytes;",
         "msg_t req {new msg_t::element_type {}};",
         "if (auto status = parseRtspMessage(req.get(), socket->msg_buf.data(), (std::size_t) (end - socket->msg_buf.data()))) {",
         "respond(socket->sock, *socket->session, nullptr, 400, \"BAD REQUEST\", 0, {});",
         "sock_close.disable();",
         "socket->read_plaintext_payload();",
         "const auto declared = find_content_length(req->options);",
         "if (declared.content != nullptr) {",
         "BOOST_LOG(debug) << \"Found Content-Length: \"sv << declared.content << \" bytes\"sv;",
         "auto content_length = declared.length;",
         "if (end - socket->crlf >= content_length) {",
         "if (end - socket->crlf > content_length) {",
         "fg.disable();",
         "print_msg(req.get());",
         "socket->handle_data(std::move(req));",
         "socket->begin = end;"
       }) {
    const auto position = block.find(marker);
    ASSERT_NE(position, std::string::npos) << marker;
    EXPECT_GE(position, next) << marker;
    next = position + marker.size();
  }
}

TEST(SourceSafetyContracts, ControlStreamDecodersStayAtTheirExtractedSeam) {
  std::ifstream input(fs::path {POLARIS_SOURCE_DIR} / "src/stream.cpp");
  ASSERT_TRUE(input.is_open());
  std::ostringstream contents;
  contents << input.rdbuf();
  const auto source = contents.str();

  // One owner for the control-message decode: the handlers call the extracted seam, and the
  // raw reinterpret_cast reads they used before extraction no longer live in stream.cpp. The
  // fuzz target reaches the same seam, so it exercises production code rather than a copy.
  EXPECT_NE(source.find("#include \"control_messages.h\""), std::string::npos);
  EXPECT_EQ(source.find("(int32_t *) payload.data()"), std::string::npos);
  EXPECT_EQ(source.find("(std::int64_t *) payload.data()"), std::string::npos);
  EXPECT_EQ(source.find("(control_encrypted_p) (payload.data() - 2)"), std::string::npos);
  EXPECT_EQ(source.find("*(uint8_t*)payload.data()"), std::string::npos);

  // The mirrored encrypted-header size the seam uses is pinned against the packed struct.
  EXPECT_NE(
    source.find("encrypted_control_header_size == sizeof(control_encrypted_t)"),
    std::string::npos
  );

  // Each handler decodes through its seam, in the dispatcher's installation order. The three
  // fixed-record handlers drop a payload too short for the record before logging or acting on
  // it, and the server-command handler applies its permission gate before that check.
  std::size_t next = 0;
  for (const std::string marker : {
         "const auto decoded = decode_loss_stats(payload);",
         "if (!decoded.present) {",
         "\"type [IDX_LOSS_STATS]\"sv",
         "const auto frames = decode_invalidate_ref_frames(payload);",
         "if (!frames.present) {",
         "\"type [IDX_INVALIDATE_REF_FRAMES]\"sv",
         "stream_stats::record_invalidate_ref_frames_request();",
         "const auto decoded = decode_input_cipher(payload);",
         "session->permission & crypto::PERM::server_cmd",
         "const auto command = decode_server_cmd_index(payload);",
         "if (!command.present) {",
         "uint8_t cmdIndex = command.index;",
         "const auto wrapper = decode_encrypted_control(payload);"
       }) {
    const auto position = source.find(marker);
    ASSERT_NE(position, std::string::npos) << marker;
    EXPECT_GE(position, next) << marker;
    next = position + marker.size();
  }
}
