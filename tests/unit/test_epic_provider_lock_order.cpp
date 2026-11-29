/** @file The official Epic provider route must refuse without changing the Library or a session. */
#include "library_source_routes_fixture.h"

namespace {
  using namespace library_route_test;
  using EpicProviderRoutes = LibrarySourceRoutes;

  const std::string provider_path = std::string("/api/apps/") + selected_uuid + "/epic-provider";
  const json official = {{"namespace", "sample"}, {"item_id", "item"}, {"artifact_id", "fixture"}, {"provider", "official"}};

  TEST_F(EpicProviderRoutes, RequiresAnOwnerSessionAndTheNormalCsrfToken) {
    serve([&](const session_t &s) {
      EXPECT_EQ(s.request("POST", provider_path, official, false).code, 401);
      EXPECT_EQ(s.request("POST", provider_path, official, true, false).code, 403);
      expect_unavailable(s.request("POST", provider_path, official));
      EXPECT_EQ(bytes(apps), before);
      EXPECT_FALSE(fs::exists(sidecar));
    });
  }

  TEST_F(EpicProviderRoutes, PreservesTheSavedRouteNamesakeAndPublication) {
    proc::ctx_t preexisting {};
    preexisting.id = "1";
    preexisting.uuid = other_uuid;
    preexisting.name = "In-memory publication";
    proc::proc.reload_configuration(proc::proc_t {proc::proc.get_env(), {preexisting}});
    serve([&](const session_t &s) {
      expect_unavailable(s.request("POST", provider_path, official));
      expect_unavailable(s.request("GET", "/api/epic/setup"));
      EXPECT_EQ(bytes(apps), before);
      EXPECT_FALSE(fs::exists(sidecar));
      const auto published = proc::proc.get_apps();
      ASSERT_EQ(published.size(), 1u);
      EXPECT_EQ(published.front().uuid, preexisting.uuid);
      EXPECT_EQ(published.front().name, preexisting.name);
    });
  }

  TEST_F(EpicProviderRoutes, RefusesWhileASavedGameIsRunningAndItsSessionIsHeld) {
    proc::ctx_t playing {};
    playing.id = "217";
    playing.uuid = selected_uuid;
    playing.name = "Saved game";
    proc::proc.set_running_app_for_tests(playing);
    auto clear = util::fail_guard([] { proc::proc.clear_running_app_for_tests(); });
    const auto lifecycle = proc::proc.session_lifecycle_identity_for_tests();
    serve([&](const session_t &s) {
      // Keep the snapshot until the bounded HTTP request returns. A provider refusal
      // must not wait for this reader, reload the Library, or stop the running title.
      {
        auto guard = proc::proc.try_session_status_guard();
        ASSERT_TRUE(guard.owns_snapshot());
        expect_unavailable(s.request("POST", provider_path, official));
      }
      auto after = proc::proc.try_session_status_guard();
      EXPECT_TRUE(after.owns_snapshot());
      EXPECT_EQ(proc::proc.get_running_app_uuid(), playing.uuid);
      EXPECT_EQ(proc::proc.session_lifecycle_identity_for_tests(), lifecycle);
      EXPECT_EQ(bytes(apps), before);
    });
  }
}  // namespace
