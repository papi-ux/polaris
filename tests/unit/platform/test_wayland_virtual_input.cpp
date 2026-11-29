/**
 * @file tests/unit/platform/test_wayland_virtual_input.cpp
 * @brief Test keyboard and wheel input on the private labwc compositor.
 */
#if defined(__linux__) && defined(POLARIS_BUILD_WAYLAND_VIRTUAL_INPUT)
  // inputtino's button enum precedes the Moonlight macros in the platform headers.
  #include <inputtino/input.hpp>
#endif
#include "../../tests_common.h"

#if defined(__linux__) && defined(POLARIS_BUILD_WAYLAND_VIRTUAL_INPUT)
  #include <linux/input-event-codes.h>
  #include <wayland-util.h>

  #include "src/platform/linux/input/inputtino_wayland_virtual_input.h"
  #include "src/platform/linux/input/inputtino_common.h"
  #include "src/platform/linux/stream_runtime.h"

  #include <fstream>
  #include <limits>
  #include <thread>

TEST(WaylandVirtualInputTests, VerticalAxisPreservesEverySignedWheelDistance) {
  for (int distance = std::numeric_limits<std::int16_t>::min(); distance <= std::numeric_limits<std::int16_t>::max(); ++distance) {
    const auto axis = platf::wayland_virtual_input::vertical_wheel_axis(distance);
    ASSERT_EQ(static_cast<int>(wl_fixed_to_double(axis.value) * 12), -distance) << distance;
    ASSERT_EQ(axis.discrete_steps, distance % 120 == 0 ? -(distance / 120) : 0) << distance;
  }
}

TEST(WaylandVirtualInputTests, ShiftPressSerializesDepressedModifierState) {
  const auto state = platf::wayland_virtual_input::modifier_state_after_key_events_for_tests(
    {
      {KEY_LEFTSHIFT, false},
    },
    "it"
  );

  ASSERT_TRUE(state.has_value());
  EXPECT_NE(0u, state->depressed);
  EXPECT_EQ(0u, state->latched);
  EXPECT_EQ(0u, state->locked);
}

TEST(WaylandVirtualInputTests, ShiftReleaseClearsDepressedModifierState) {
  const auto state = platf::wayland_virtual_input::modifier_state_after_key_events_for_tests(
    {
      {KEY_LEFTSHIFT, false},
      {KEY_LEFTSHIFT, true},
    },
    "it"
  );

  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(0u, state->depressed);
  EXPECT_EQ(0u, state->latched);
  EXPECT_EQ(0u, state->locked);
}

TEST(WaylandVirtualInputTests, AltGrPressSerializesDepressedModifierStateForItalianLayout) {
  const auto state = platf::wayland_virtual_input::modifier_state_after_key_events_for_tests(
    {
      {KEY_RIGHTALT, false},
    },
    "it"
  );

  ASSERT_TRUE(state.has_value());
  EXPECT_NE(0u, state->depressed);
}

// The integration runner owns a fresh home, Wayland directory, session bus and GTK client.
TEST(WaylandVirtualInputTests, DISABLED_FirstKeyOnFocusedLabwcClient) {
  using namespace std::chrono_literals;
  const auto *directory = std::getenv("POLARIS_FIRST_KEY_FIXTURE");
  ASSERT_NE(directory, nullptr) << "Run tests/integration/test_labwc_first_key.py";
  const std::filesystem::path fixture {directory};
  const auto read_line = [&](const char *name) {
    std::ifstream stream(fixture / name);
    std::string line;
    std::getline(stream, line);
    return line;
  };
  const auto wait_for = [&](const char *name, std::chrono::milliseconds timeout = 10s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (read_line(name).empty() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(10ms);
    }
    return read_line(name);
  };

  const auto previous_headless = config::video.linux_display.headless_mode;
  const auto previous_keyboard = config::input.keyboard;
  config::video.linux_display.headless_mode = true;
  config::input.keyboard = true;
  auto cleanup = util::fail_guard([&] {
    stream_runtime::labwc::stop();
    config::video.linux_display.headless_mode = previous_headless;
    config::input.keyboard = previous_keyboard;
  });
  ASSERT_TRUE(stream_runtime::labwc::start(800, 600, 60));
  std::ofstream(fixture / "socket") << stream_runtime::labwc::wayland_socket() << '\n';
  ASSERT_EQ(wait_for("mapped"), "mapped");
  EXPECT_EQ(wait_for("focused", 2s), "keyboard")
    << "The mapped client should already have keyboard focus before the first key";

  platf::input_raw_t input;
  ASSERT_TRUE(input.wayland_input.keyboard_update(0x0D, false));
  // On the lazy baseline this press creates the seat's keyboard. Give the
  // client time to bind it so that its matching release can still be observed.
  EXPECT_EQ(wait_for("focused"), "keyboard");
  for (const auto &[key, release] : std::vector<std::pair<int, bool>> {
         {0x0D, true}, {0xA2, false}, {0x4D, false}, {0x4D, true},
         {0xA2, true}, {0x4D, false}, {0x4D, true}, {0x42, false}, {0x42, true}
       }) {
    ASSERT_TRUE(input.wayland_input.keyboard_update(key, release));
  }
  ASSERT_EQ(wait_for("observed"), "done");
  std::ifstream stream(fixture / "keys");
  std::vector<std::string> events;
  for (std::string line; std::getline(stream, line);) events.push_back(line);
  // GTK hardware keycodes are evdev + 8. M's third column records its Ctrl state.
  const std::vector<std::string> expected {
    "36 down", "36 up", "37 down", "58 down ctrl", "58 up ctrl",
    "37 up", "58 down plain", "58 up plain", "56 down", "56 up"
  };
  EXPECT_EQ(events, expected);
}
#endif
