/**
 * @file tests/unit/platform/test_gamescope_session_helper.cpp
 * @brief Test polaris-gamescope-session launcher resolution and bundle coherence checks.
 */
#include "../../tests_common.h"

#ifdef __linux__

#include <src/platform/linux/gamescope_session_helper.h>
#include <src/platform/linux/gamescope_build.h>
#include <src/platform/linux/session_launch_linux.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace std::literals;
namespace fs = std::filesystem;
namespace helper = platf::gamescope_session_helper;

namespace {
  struct scratch_t {
    fs::path root;

    scratch_t() {
      auto pattern = (fs::temp_directory_path() / "polaris-gamescope-helper-XXXXXX").string();
      const char *made = mkdtemp(pattern.data());
      if (made == nullptr) {
        throw std::runtime_error("mkdtemp failed");
      }
      root = made;
    }

    ~scratch_t() {
      std::error_code ec;
      fs::remove_all(root, ec);
    }

    fs::path file(const std::string &relative, const std::string &content, bool executable) const {
      const auto path = root / relative;
      fs::create_directories(path.parent_path());
      {
        std::ofstream out(path, std::ios::binary);
        out << content;
      }
      fs::permissions(
        path,
        executable ? fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read | fs::perms::others_exec :
                     fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read,
        fs::perm_options::replace
      );
      return path;
    }
  };

  // Points XDG_RUNTIME_DIR at a private scratch directory and restores it.
  struct runtime_dir_t {
    fs::path path;
    std::optional<std::string> previous;

    explicit runtime_dir_t(fs::path where):
        path(std::move(where)) {
      if (const char *value = std::getenv("XDG_RUNTIME_DIR")) previous = value;
      fs::create_directories(path);
      fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
      setenv("XDG_RUNTIME_DIR", path.c_str(), 1);
    }

    ~runtime_dir_t() {
      if (previous) setenv("XDG_RUNTIME_DIR", previous->c_str(), 1);
      else unsetenv("XDG_RUNTIME_DIR");
    }
  };

  // The session's layer list in order: each entry is a directory holding exactly one manifest,
  // given as entry -> (manifest name, link target). Two manifests in one entry fail the test.
  std::vector<std::pair<fs::path, std::pair<std::string, fs::path>>> layer_entries(const std::string &value) {
    std::vector<std::pair<fs::path, std::pair<std::string, fs::path>>> entries;
    std::size_t start = 0;
    while (start <= value.size()) {
      const auto end = std::min(value.find(':', start), value.size());
      const fs::path directory = value.substr(start, end - start);
      const std::vector<fs::directory_entry> members {fs::directory_iterator {directory}, fs::directory_iterator {}};
      EXPECT_EQ(members.size(), 1u) << directory << " must hold exactly one manifest";
      if (!members.empty()) {
        const auto &member = members.front();
        entries.emplace_back(directory, std::make_pair(member.path().filename().string(),
                                                       member.is_symlink() ? fs::read_symlink(member.path()) : fs::path {}));
      }
      start = end + 1;
    }
    return entries;
  }

  const std::string module_body = "#!/bin/bash\n# shared body\nset -euo pipefail\necho session\n"s;
  const std::string library_body = "polaris_validate_marker() { :; }\n"s;
}  // namespace

namespace gb = platf::gamescope_build;

TEST(GamescopeBuildTests, ResolvesOverrideThenPackageThenPathAndReportsEachInvalidOverride) {
  scratch_t scratch;
  const auto lib = fs::path(POLARIS_SOURCE_DIR) / "nix/modules/polaris-gamescope-runtime-lib.sh";
  const auto stock = scratch.file("system/gamescope", "#!/bin/sh\necho 'gamescope version 3.16.25' >&2\n", true);
  const auto pkg = scratch.file("companion/bin/gamescope",
    "#!/bin/sh\necho '[gamescope] console: gamescope version ff6b924++polhdr2 (gcc)' >&2\nexit 1\n", true);
  const auto admin = scratch.file("custom/prod", "#!/bin/sh\necho 'gamescope version 3.16+polhdr1 (gcc)'\n", true);
  const auto other = scratch.file("other", "#!/bin/sh\necho 'notgamescope version 3.16+polhdr2'\n", true);
  const auto disabled = scratch.file("disabled", "gamescope version +polhdr2", false);

  EXPECT_EQ(gb::resolve(lib, "", pkg, stock).executable, fs::canonical(pkg));
  const auto choice = gb::resolve(lib, admin, pkg, stock);
  EXPECT_EQ(choice.executable, fs::canonical(admin));
  EXPECT_EQ(choice.source, "override");
  EXPECT_EQ(choice.stamp, "+polhdr1");
  EXPECT_TRUE(choice.diagnostic.empty());

  for (const auto &invalid : {other, disabled, scratch.root / "absent"}) {
    const auto fallback = gb::resolve(lib, invalid, pkg, stock);
    EXPECT_EQ(fallback.executable, fs::canonical(pkg));
    EXPECT_EQ(fallback.stamp, "+polhdr2");
    EXPECT_NE(fallback.diagnostic.find(invalid.string()), std::string::npos);
    EXPECT_NE(fallback.diagnostic.find("fallback: packaged " + fs::canonical(pkg).string()), std::string::npos);
  }
  const auto distro = gb::resolve(lib, "", {}, stock);
  EXPECT_EQ(distro.executable, fs::canonical(stock));
  EXPECT_EQ(distro.stamp, "unstamped");
  EXPECT_FALSE(distro.hdr_enabled(true));
  const auto empty_version = scratch.file("fedora/gamescope", "#!/bin/sh\necho 'gamescope version  (gcc 16.2.1)' >&2\n", true);
  const auto fedora = gb::resolve(lib, "", {}, empty_version);
  EXPECT_EQ(fedora.executable, fs::canonical(empty_version));
  EXPECT_EQ(fedora.stamp, "unstamped");
  EXPECT_FALSE(fedora.hdr_enabled(true));
  const auto unidentified = scratch.file("unknown/gamescope", "#!/bin/sh\necho 'gamescope version  (development build)' >&2\n", true);
  const auto unknown = gb::resolve(lib, "", {}, unidentified);
  EXPECT_EQ(unknown.executable, fs::canonical(unidentified));
  EXPECT_EQ(unknown.stamp, "unknown");
  EXPECT_FALSE(unknown.hdr_enabled(true));
  const auto hung = scratch.file("hung", "#!/bin/sh\necho 'gamescope version v1+polhdr2'\nexec /bin/sleep 30\n", true);
  const auto after_timeout = gb::resolve(lib, hung, {}, stock);
  EXPECT_EQ(after_timeout.executable, fs::canonical(stock));
  EXPECT_NE(after_timeout.diagnostic.find("fallback: PATH"), std::string::npos);
  EXPECT_FALSE(after_timeout.hdr_enabled(true));
  EXPECT_TRUE(gb::resolve(lib, "", {}, {}).executable.empty());
}

TEST(GamescopeBuildTests, NamesAnUnsearchablePackageDirectoryWithOrWithoutAFallback) {
  scratch_t scratch;
  namespace gb = platf::gamescope_build;
  const auto lib = fs::path(POLARIS_SOURCE_DIR) / "nix/modules/polaris-gamescope-runtime-lib.sh";
  const auto parent = scratch.root / "usr/libexec/polaris";
  const auto pkg = scratch.file("usr/libexec/polaris/gamescope/bin/gamescope", "#!/bin/sh\necho 'gamescope version v1+polhdr2'\n", true);
  const auto stock = scratch.file("usr/bin/gamescope", "#!/bin/sh\necho 'gamescope version stock'\n", true);
  fs::permissions(parent, fs::perms::owner_read | fs::perms::owner_write);
  std::error_code error;
  if (fs::exists(pkg, error)) {
    fs::permissions(parent, fs::perms::owner_all);
    GTEST_SKIP() << "test process bypasses directory search permissions";
  }

  const auto missing = gb::resolve(lib, "", pkg, {});
  EXPECT_TRUE(missing.executable.empty());
  EXPECT_NE(missing.diagnostic.find("Cannot traverse " + parent.string()), std::string::npos);
  const auto fallback = gb::resolve(lib, "", pkg, stock);
  EXPECT_FALSE(fallback.hdr_enabled(true));
  EXPECT_EQ(fallback.source, "PATH");
  EXPECT_NE(fallback.diagnostic.find("Cannot traverse " + parent.string()), std::string::npos);
  EXPECT_NE(fallback.diagnostic.find("fallback: PATH"), std::string::npos);

  fs::permissions(parent, fs::perms::owner_all);
  EXPECT_FALSE(gb::cached(lib, "", pkg, stock));
  const auto restored = gb::resolve(lib, "", pkg, stock);
  EXPECT_EQ(restored.source, "packaged");
  EXPECT_TRUE(restored.diagnostic.empty());
  EXPECT_TRUE(restored.hdr_enabled(true));
}

TEST(GamescopeBuildTests, CachesStampByExecutableIdentityAndMtimeAndRejectsLookalikes) {
  scratch_t scratch;
  const auto lib = fs::path(POLARIS_SOURCE_DIR) / "nix/modules/polaris-gamescope-runtime-lib.sh";
  const auto counter = scratch.root / "probes";
  const auto script = [&counter](std::string stamp) {
    return "#!/bin/sh\nprintf x >> '" + counter.string() + "'\necho 'gamescope version v1" + stamp + " (gcc)'\n";
  };
  const auto binary = scratch.file("private/bin/gamescope", script("+polhdr2"), true);
  EXPECT_EQ(gb::resolve(lib, binary, {}, {}).stamp, "+polhdr2");
  EXPECT_EQ(gb::resolve(lib, binary, {}, {}).stamp, "+polhdr2");
  EXPECT_EQ(fs::file_size(counter), 1u);
  const auto first_mtime = fs::last_write_time(binary);
  scratch.file("private/bin/gamescope", script("+polhdr2extra"), true);
  fs::last_write_time(binary, first_mtime + std::chrono::seconds(1));
  EXPECT_FALSE(gb::resolve(lib, binary, {}, {}).hdr_enabled(true));
  EXPECT_EQ(fs::file_size(counter), 2u);
  const auto replacement = scratch.file("private/bin/replacement", script("+polhdr3"), true);
  fs::last_write_time(replacement, fs::last_write_time(binary));
  fs::rename(replacement, binary);
  EXPECT_TRUE(gb::resolve(lib, binary, {}, {}).hdr_enabled(true));
  EXPECT_EQ(fs::file_size(counter), 3u);
}

TEST(GamescopeBuildTests, RequiresRequestAndStampedProducerAndMatchingIdleFlags) {
  const gb::selection_t patched {.executable = "/private/bin/gamescope", .stamp = "+polhdr2"};
  const gb::selection_t stock {.executable = "/usr/bin/gamescope", .stamp = "unstamped"};
  EXPECT_TRUE(patched.hdr_enabled(true));
  EXPECT_FALSE(patched.hdr_enabled(false));
  EXPECT_FALSE(stock.hdr_enabled(true));
  EXPECT_FALSE(stock.hdr_enabled(false));
  EXPECT_FALSE(stock.can_attach(stock.executable, true, true));
  EXPECT_FALSE(stock.can_attach(stock.executable, true, false));
  EXPECT_FALSE(patched.can_attach(stock.executable, true, true));
  EXPECT_FALSE(patched.can_attach(patched.executable, true, false));
  EXPECT_FALSE(patched.can_attach(patched.executable, false, true));
  EXPECT_TRUE(patched.can_attach("/private/bin/.gamescope-wrapped", true, true));
  EXPECT_FALSE(patched.can_attach("/other/bin/.gamescope-wrapped", true, true));
  EXPECT_TRUE(gb::same_build("/private/bin/.gamescope-wrapped", patched.executable));
  EXPECT_TRUE(stock.can_attach(stock.executable, false, false));
}

TEST(GamescopeBuildTests, OnlyTheSessionChildGetsPrivateLayerAndReaperSearchPaths) {
  scratch_t scratch;
  const auto reaper = scratch.file("private/bin/gamescopereaper", "", true);
  const auto lib = scratch.file("private/lib64/wsi.so", "", false);
  const auto record = R"({"layer":{"name":"VK_LAYER_FROG_gamescope_wsi_x86_64","library_path":")" + lib.string() + R"("}})";
  const auto manifest = scratch.file("private/share/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.x86_64.json", record, false);
  scratch.file("other/location.json", record, false);
  const auto unrelated = scratch.file("other/overlay.json", R"({"layer":{"name":"VK_LAYER_overlay"}})", false);
  const gb::selection_t build {.executable = scratch.root / "private/bin/gamescope", .stamp = "+polhdr2", .manifest = manifest};
  const runtime_dir_t runtime(scratch.root / "run");
  session_launch_linux::env_t desktop;
  desktop["PATH"] = "/usr/bin";
  desktop["DISABLE_GAMESCOPE_WSI"] = "1";
  desktop["VK_IMPLICIT_LAYER_PATH"] = unrelated.parent_path().string();
  auto child = desktop;
  ASSERT_TRUE(session_launch_linux::apply_gamescope_build_env(child, build));
  EXPECT_EQ(child["PATH"].to_string(), build.executable.parent_path().string() + ":/usr/bin");
  // #798: pressure-vessel takes only directories from this variable, and a native
  // app's Vulkan loader reads a directory in unsorted readdir order. So each manifest
  // gets a private directory of its own, listed in loader order.
  const auto layers = child["VK_IMPLICIT_LAYER_PATH"].to_string();
  const auto selection = fs::path(layers.substr(0, layers.find(':'))).parent_path();
  EXPECT_EQ(selection.parent_path(), runtime.path / "polaris-gamescope-layers");
  EXPECT_EQ(selection.filename().string().size(), 64u);
  ASSERT_TRUE(fs::is_directory(fs::symlink_status(selection)));
  EXPECT_EQ(fs::status(selection).permissions() & fs::perms::all, fs::perms::owner_all);
  const std::vector<std::pair<fs::path, std::pair<std::string, fs::path>>> expected_entries {
    {selection / "000", {"VkLayer_FROG_gamescope_wsi.x86_64.json", manifest}},
    {selection / "001", {"overlay.json", unrelated}},
  };
  EXPECT_EQ(layer_entries(layers), expected_entries);
  for (const auto &entry : expected_entries) {
    EXPECT_EQ(fs::status(entry.first).permissions() & fs::perms::all, fs::perms::owner_all) << entry.first;
  }
  auto again = desktop;
  ASSERT_TRUE(session_launch_linux::apply_gamescope_build_env(again, build));
  EXPECT_EQ(again["VK_IMPLICIT_LAYER_PATH"].to_string(), layers) << "the same selection shares its directories";
  EXPECT_EQ(child["POLARIS_SESSION_GAMESCOPE_REAPER"].to_string(), (scratch.root / "private/bin/gamescopereaper").string());
  EXPECT_TRUE(child["DISABLE_GAMESCOPE_WSI"].to_string().empty());
  EXPECT_EQ(desktop["DISABLE_GAMESCOPE_WSI"].to_string(), "1");
  EXPECT_EQ(desktop["PATH"].to_string(), "/usr/bin");
  EXPECT_EQ(desktop["VK_IMPLICIT_LAYER_PATH"].to_string(), unrelated.parent_path().string());
  fs::remove(lib);
  EXPECT_FALSE(session_launch_linux::apply_gamescope_build_env(child, build));
  scratch.file("private/lib64/wsi.so", "", false);
  fs::remove(reaper);
  EXPECT_FALSE(session_launch_linux::apply_gamescope_build_env(child, build));
}

TEST(GamescopeSessionHelperTests, PrefersLauncherBesideBinaryOverPath) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  const auto stale = scratch.file("home/.local/bin/polaris-gamescope-session", "old\n", true);

  const auto resolution = helper::resolve(beside.parent_path(), stale, {}, {});

  EXPECT_EQ(resolution.helper, beside);
  EXPECT_EQ(resolution.shadowed, stale);
  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::unknown);
}

// #745: a packager whose wrapper exports the session environment names it, and it runs, where the
// copy beside the binary used to win and the wrapper never ran.
TEST(GamescopeSessionHelperTests, ALauncherNamedByTheEnvironmentWinsOverBothCopies) {
  scratch_t scratch;
  const auto beside = scratch.file("store/polaris/bin/polaris-gamescope-session", module_body, true);
  const auto wrapper = scratch.file("store/session/bin/polaris-gamescope-session", "#!/bin/bash\nexport POLARIS_GAMESCOPE_BIN=/store/gamescope\n" + module_body, true);
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);

  const auto resolution = helper::resolve(beside.parent_path(), wrapper, bundled, {}, wrapper);

  EXPECT_EQ(resolution.helper, wrapper);
  EXPECT_TRUE(resolution.from_override);
  EXPECT_TRUE(resolution.shadowed.empty()) << "the launcher on PATH is the one named, so nothing is shadowed";
  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::wrapped) << "the wrapper embeds the shipped module";
  EXPECT_TRUE(helper::advisories(resolution).empty());
  EXPECT_NE(helper::summary(resolution).find("POLARIS_GAMESCOPE_SESSION"), std::string::npos);
}

TEST(GamescopeSessionHelperTests, ANamedLauncherShadowsNothingElseOnPath) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  const auto named = scratch.file("opt/polaris/polaris-gamescope-session", module_body, true);
  const auto on_path = scratch.file("home/.local/bin/polaris-gamescope-session", "old\n", true);

  const auto resolution = helper::resolve(beside.parent_path(), on_path, {}, {}, named);

  EXPECT_EQ(resolution.helper, named);
  EXPECT_TRUE(resolution.shadowed.empty()) << "the shadowed advisory is about a stale copy ahead of the packaged one";
}

TEST(GamescopeSessionHelperTests, ANamedLauncherThatCannotRunIsReportedAndNotUsed) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  const auto not_executable = scratch.file("opt/polaris/polaris-gamescope-session", module_body, false);
  const auto missing = scratch.root / "nowhere/polaris-gamescope-session";

  // Joined into the session's commands, a name with a space splits, and a relative one depends on
  // the working directory.
  const auto spaced = scratch.file("opt/my polaris/polaris-gamescope-session", module_body, true);
  const fs::path relative {"polaris-gamescope-session"};

  for (const auto &named : {not_executable, missing, spaced, relative}) {
    const auto resolution = helper::resolve(beside.parent_path(), {}, {}, {}, named);
    EXPECT_EQ(resolution.helper, beside);
    EXPECT_FALSE(resolution.from_override);
    EXPECT_EQ(resolution.override_ignored, named);
    const auto advisories = helper::advisories(resolution);
    ASSERT_EQ(advisories.size(), 1u);
    EXPECT_NE(advisories[0].find("POLARIS_GAMESCOPE_SESSION"), std::string::npos);
    EXPECT_NE(advisories[0].find(named.string()), std::string::npos);
    EXPECT_NE(advisories[0].find(beside.string()), std::string::npos);
  }
}

TEST(GamescopeSessionHelperTests, FallsBackToPathWhenNothingIsBeside) {
  scratch_t scratch;
  fs::create_directories(scratch.root / "usr/bin");
  const auto on_path = scratch.file("usr/local/bin/polaris-gamescope-session", module_body, true);

  const auto resolution = helper::resolve(scratch.root / "usr/bin", on_path, {}, {});

  EXPECT_EQ(resolution.helper, on_path);
  EXPECT_TRUE(resolution.shadowed.empty());
}

TEST(GamescopeSessionHelperTests, IgnoresNonExecutableSibling) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, false);
  const auto on_path = scratch.file("usr/local/bin/polaris-gamescope-session", module_body, true);

  const auto resolution = helper::resolve(beside.parent_path(), on_path, {}, {});

  EXPECT_EQ(resolution.helper, on_path);
  EXPECT_TRUE(resolution.shadowed.empty());
}

TEST(GamescopeSessionHelperTests, ReportsNothingWhenNoLauncherExists) {
  scratch_t scratch;
  fs::create_directories(scratch.root / "usr/bin");

  const auto resolution = helper::resolve(scratch.root / "usr/bin", {}, {}, {});

  EXPECT_TRUE(resolution.helper.empty());
  EXPECT_TRUE(resolution.shadowed.empty());
  EXPECT_TRUE(helper::advisories(resolution).empty());
  EXPECT_NE(helper::summary(resolution).find("no polaris-gamescope-session launcher"), std::string::npos);
}

TEST(GamescopeSessionHelperTests, RunsTheBundledCopyWhenNothingIsInstalled) {
  scratch_t scratch;
  fs::create_directories(scratch.root / "AppDir/usr/bin");
  const auto bundled = scratch.file("AppDir/usr/share/polaris/assets/gamescope/polaris-gamescope-session.sh", module_body, true);
  const auto bundled_lib = scratch.file("AppDir/usr/share/polaris/assets/gamescope/polaris-gamescope-runtime-lib.sh", library_body, false);

  const auto resolution = helper::resolve(scratch.root / "AppDir/usr/bin", {}, bundled, bundled_lib);

  EXPECT_EQ(resolution.helper, bundled);
  EXPECT_TRUE(resolution.bundled_fallback);
  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::exact);
  EXPECT_TRUE(resolution.shadowed.empty());
  EXPECT_TRUE(helper::advisories(resolution).empty());
  EXPECT_NE(helper::summary(resolution).find("reference copy shipped with this build"), std::string::npos);
}

TEST(GamescopeSessionHelperTests, DoesNotRunANonExecutableBundledCopy) {
  scratch_t scratch;
  fs::create_directories(scratch.root / "usr/bin");
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);

  const auto resolution = helper::resolve(scratch.root / "usr/bin", {}, bundled, {});

  EXPECT_TRUE(resolution.helper.empty());
  EXPECT_FALSE(resolution.bundled_fallback);
}

TEST(GamescopeSessionHelperTests, UnknownBinaryDirectoryUsesPath) {
  scratch_t scratch;
  const auto on_path = scratch.file("usr/local/bin/polaris-gamescope-session", module_body, true);

  const auto resolution = helper::resolve(std::nullopt, on_path, {}, {});

  EXPECT_EQ(resolution.helper, on_path);
}

TEST(GamescopeSessionHelperTests, PathHitOnTheSameFileIsNotShadowing) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  fs::create_directories(scratch.root / "alias");
  const auto alias = scratch.root / "alias/polaris-gamescope-session";
  fs::create_symlink(beside, alias);

  const auto resolution = helper::resolve(beside.parent_path(), alias, {}, {});

  EXPECT_EQ(resolution.helper, beside);
  EXPECT_TRUE(resolution.shadowed.empty());
  EXPECT_TRUE(helper::advisories(resolution).empty());
}

TEST(GamescopeSessionHelperTests, PackagedCopyMatchesBundleExactly) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  const auto lib = scratch.file("usr/bin/polaris-gamescope-runtime-lib.sh", library_body, false);
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);
  const auto bundled_lib = scratch.file("assets/gamescope/polaris-gamescope-runtime-lib.sh", library_body, false);

  const auto resolution = helper::resolve(beside.parent_path(), {}, bundled, bundled_lib);

  EXPECT_EQ(resolution.bundled, bundled);
  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::exact);
  EXPECT_EQ(resolution.runtime_lib, lib);
  EXPECT_EQ(resolution.runtime_lib_match, helper::bundle_match_t::exact);
  EXPECT_TRUE(helper::advisories(resolution).empty());
  EXPECT_NE(helper::summary(resolution).find("identical to the module this build ships"), std::string::npos);
}

TEST(GamescopeSessionHelperTests, WrapperEmbeddingTheBundledModuleIsCurrent) {
  scratch_t scratch;
  const auto wrapper = "#!/usr/bin/env bash\nexport POLARIS_GAMESCOPE_BIN=gamescope\n"s + library_body + module_body;
  const auto on_path = scratch.file("nix/bin/polaris-gamescope-session", wrapper, true);
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);
  const auto bundled_lib = scratch.file("assets/gamescope/polaris-gamescope-runtime-lib.sh", library_body, false);

  const auto resolution = helper::resolve(std::nullopt, on_path, bundled, bundled_lib);

  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::wrapped);
  // Nix inlines the library, so no sibling exists and nothing is reported.
  EXPECT_TRUE(resolution.runtime_lib.empty());
  EXPECT_EQ(resolution.runtime_lib_match, helper::bundle_match_t::unknown);
  EXPECT_TRUE(helper::advisories(resolution).empty());
}

TEST(GamescopeSessionHelperTests, LauncherFromAnotherCheckoutIsFlagged) {
  scratch_t scratch;
  const auto stale = scratch.file("usr/local/bin/polaris-gamescope-session", "#!/usr/bin/env bash\n# header\nold body\n", true);
  const auto stale_lib = scratch.file("usr/local/bin/polaris-gamescope-runtime-lib.sh", "old library\n", false);
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);
  const auto bundled_lib = scratch.file("assets/gamescope/polaris-gamescope-runtime-lib.sh", library_body, false);
  fs::create_directories(scratch.root / "usr/bin");

  const auto resolution = helper::resolve(scratch.root / "usr/bin", stale, bundled, bundled_lib);

  EXPECT_EQ(resolution.helper, stale);
  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::mismatch);
  EXPECT_EQ(resolution.runtime_lib, stale_lib);
  EXPECT_EQ(resolution.runtime_lib_match, helper::bundle_match_t::mismatch);

  const auto advisories = helper::advisories(resolution);
  ASSERT_EQ(advisories.size(), 2u);
  EXPECT_NE(advisories[0].find(stale.string()), std::string::npos);
  EXPECT_NE(advisories[0].find(bundled.string()), std::string::npos);
  EXPECT_NE(advisories[0].find("different checkout"), std::string::npos);
  EXPECT_NE(advisories[1].find(stale_lib.string()), std::string::npos);
}

TEST(GamescopeSessionHelperTests, ShadowedStaleCopyIsNamedButNotUsed) {
  scratch_t scratch;
  const auto beside = scratch.file("usr/bin/polaris-gamescope-session", module_body, true);
  const auto stale = scratch.file("home/.local/bin/polaris-gamescope-session", "old\n", true);
  const auto bundled = scratch.file("assets/gamescope/polaris-gamescope-session.sh", module_body, false);

  const auto resolution = helper::resolve(beside.parent_path(), stale, bundled, {});

  EXPECT_EQ(resolution.session_match, helper::bundle_match_t::exact);
  const auto advisories = helper::advisories(resolution);
  ASSERT_EQ(advisories.size(), 1u);
  EXPECT_NE(advisories[0].find(beside.string()), std::string::npos);
  EXPECT_NE(advisories[0].find(stale.string()), std::string::npos);
  EXPECT_NE(advisories[0].find("scripts/install"), std::string::npos);
}

TEST(GamescopeSessionHelperTests, MatchKeysAreStableWords) {
  // The Doctor probe publishes these words; the web report switches on them.
  EXPECT_EQ(helper::match_key(helper::bundle_match_t::exact), "exact");
  EXPECT_EQ(helper::match_key(helper::bundle_match_t::wrapped), "wrapped");
  EXPECT_EQ(helper::match_key(helper::bundle_match_t::mismatch), "mismatch");
  EXPECT_EQ(helper::match_key(helper::bundle_match_t::unknown), "unknown");
}

TEST(GamescopeSessionHelperTests, CompareWithBundleClassifiesContent) {
  EXPECT_EQ(helper::compare_with_bundle("", module_body), helper::bundle_match_t::unknown);
  EXPECT_EQ(helper::compare_with_bundle(module_body, ""), helper::bundle_match_t::unknown);
  EXPECT_EQ(helper::compare_with_bundle(module_body, module_body), helper::bundle_match_t::exact);
  EXPECT_EQ(helper::compare_with_bundle("prefix\n" + module_body, module_body), helper::bundle_match_t::wrapped);
  EXPECT_EQ(helper::compare_with_bundle(module_body.substr(0, module_body.size() - 1), module_body), helper::bundle_match_t::mismatch);
}

#endif  // __linux__
