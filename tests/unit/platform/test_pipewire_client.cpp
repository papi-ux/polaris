#include "../../tests_common.h"

#if defined(POLARIS_BUILD_PIPEWIRE) || defined(POLARIS_BUILD_PORTAL)

#include "src/platform/linux/pipewire_client.h"

#include <latch>
#include <thread>
#include <unistd.h>

TEST(PipeWireClient, AudioUsesPulseWhenAnotherThreadRequiresIt) {
  std::latch release_peer {1};
  std::jthread peer {[&] { release_peer.wait(); }};

  const pipewire_client::api_t api {
    [](__user_cap_header_struct *header, __user_cap_data_struct *sets) -> long {
      if (header->pid != gettid()) sets[1].permitted = 1;
      return 0;
    },
    [] { ADD_FAILURE() << "PipeWire initialized"; },
  };
  EXPECT_FALSE(pipewire_client::initialize(api));
  const auto result = pipewire_client::open_microphone(true,
    [] { ADD_FAILURE() << "Native microphone opened"; return 1; }, [] { return 2; }, api);
  EXPECT_EQ(result, 2);
  release_peer.count_down();
}

TEST(PipeWireClient, RechecksAtEachOpenAndKeepsTheAudioFallback) {
  static bool clear;
  static int initializations;
  clear = false;
  initializations = 0;
  const pipewire_client::api_t api {
    [](__user_cap_header_struct *, __user_cap_data_struct *sets) -> long {
      sets[0].permitted = clear ? 0 : 1;
      return 0;
    },
    [] { ++initializations; },
  };
  int native_calls = 0;
  int pulse_calls = 0;
  const auto native = [&] { ++native_calls; return 1; };
  const auto pulse = [&] { ++pulse_calls; return 2; };
  EXPECT_EQ(pipewire_client::open_microphone(true, native, pulse, api), 2);
  clear = true;
  EXPECT_EQ(pipewire_client::open_microphone(true, native, pulse, api), 1);
  EXPECT_EQ(pipewire_client::open_microphone(false, native, pulse, api), 2);
  EXPECT_EQ(pipewire_client::open_microphone(true, [] { return 0; }, pulse, api), 2);
  EXPECT_EQ(initializations, 2);
  EXPECT_EQ(native_calls, 1);
  EXPECT_EQ(pulse_calls, 3);
}

TEST(PipeWireClient, AnUnreadableThreadSkipsNativeSetup) {
  const pipewire_client::api_t api {
    [](__user_cap_header_struct *, __user_cap_data_struct *) -> long { return -1; },
    [] { ADD_FAILURE() << "PipeWire initialized"; },
  };
  EXPECT_FALSE(pipewire_client::initialize(api));
}

#endif
