#include "../tests_common.h"

#include "src/video.h"

TEST(VideoAnnouncedVideoTests, ClientRequestSetsSizeAndRatesWhenNotPinned) {
  video::config_t config {};

  ASSERT_TRUE(video::configure_announced_video(
    config, 2560, 1440, 144, 14400, 60000, true, false, 1920, 1080
  ));
  EXPECT_EQ(config.width, 2560);
  EXPECT_EQ(config.height, 1440);
  EXPECT_EQ(config.framerate, 144);
  EXPECT_EQ(config.stream_rate.num, 144);
  EXPECT_EQ(config.stream_rate.den, 1);
  EXPECT_EQ(config.encode_rate.num, 60);
  EXPECT_EQ(config.encode_rate.den, 1);
  EXPECT_EQ(config.encodingFramerate, 60000);
}

TEST(VideoAnnouncedVideoTests, PinnedDisplayOverrideAlsoBoundsEncodedVideo) {
  video::config_t config {};

  ASSERT_TRUE(video::configure_announced_video(
    config, 2560, 1440, 144, 14400, 60000, true, true, 1280, 720
  ));
  EXPECT_EQ(config.width, 1280);
  EXPECT_EQ(config.height, 720);
  EXPECT_EQ(config.framerate, 60);
  EXPECT_EQ(config.stream_rate.num, 60);
  EXPECT_EQ(config.stream_rate.den, 1);
  EXPECT_EQ(config.encode_rate.num, 60);
  EXPECT_EQ(config.encode_rate.den, 1);
  EXPECT_EQ(config.encodingFramerate, 60000);
}

TEST(VideoAnnouncedVideoTests, PinnedDisplayOverrideKeepsExactFractionalHostRate) {
  video::config_t config {};

  ASSERT_TRUE(video::configure_announced_video(
    config, 2560, 1440, 144, 14400, 59940, false, true, 1280, 720
  ));
  EXPECT_EQ(config.width, 1280);
  EXPECT_EQ(config.height, 720);
  EXPECT_EQ(config.framerate, 60);
  EXPECT_EQ(config.stream_rate.num, 2997);
  EXPECT_EQ(config.stream_rate.den, 50);
  EXPECT_EQ(config.encode_rate.num, 2997);
  EXPECT_EQ(config.encode_rate.den, 50);
  EXPECT_EQ(config.encodingFramerate, 59940);
}

TEST(VideoAnnouncedVideoTests, PinnedDisplayOverrideWithoutUsableSizeKeepsClientRequest) {
  video::config_t config {};

  ASSERT_TRUE(video::configure_announced_video(
    config, 1920, 1080, 60, 6000, 60000, true, true, 0, 720
  ));
  EXPECT_EQ(config.width, 1920);
  EXPECT_EQ(config.height, 1080);
  EXPECT_EQ(config.framerate, 60);
}

TEST(VideoAnnouncedVideoTests, RejectsInvalidLaunchRate) {
  video::config_t config {};

  EXPECT_FALSE(video::configure_announced_video(
    config, 1920, 1080, 60, 6000, 0, true, false, 1280, 720
  ));
  EXPECT_FALSE(video::configure_announced_video(
    config, 1920, 1080, 60, 6000, 0, true, true, 1280, 720
  ));
}
