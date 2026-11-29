#include "../tests_common.h"

#include <filesystem>
#include <fstream>
#include <src/play_history.h>

namespace {
  using namespace std::chrono_literals;

  class PlayHistory: public testing::Test {
  protected:
    std::filesystem::path folder = std::filesystem::temp_directory_path() /
      ("polaris-play-history-" + std::to_string(play_history::clock::now().time_since_epoch().count()));
    std::filesystem::path file = folder / "play-history.json";
    play_history::journal_t journal {file};
    play_history::clock::time_point base = play_history::clock::now();

    void SetUp() override {
      std::filesystem::create_directory(folder);
      std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
    }
    void TearDown() override { std::filesystem::remove_all(folder); }
  };

  TEST_F(PlayHistory, UnstartedStreamsAndDisconnectGapsDoNotCount) {
    journal.finish(9, base);
    journal.start(8, "", "deck", "Steam Deck", base);
    journal.finish(8, base + 1h);
    EXPECT_FALSE(std::filesystem::exists(file));
    journal.start(1, "first", "deck", "Steam Deck", base + 2h);
    journal.finish(1, base + 3h);
    journal.finish(1, base + 4h);
    journal.start(2, "first", "deck", "Renamed Deck", base + 5h);
    journal.finish(2, base + 6h);
    play_history::journal_t reopened {file};
    const auto saved = reopened.snapshot();
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->size(), 1U);
    const auto &played = saved->at("first");
    EXPECT_EQ(played.milliseconds, 7200000);
    EXPECT_EQ(played.devices.at("deck").name, "Renamed Deck");
    EXPECT_EQ(played.devices.at("deck").milliseconds, played.milliseconds);
    EXPECT_GT(played.last_streamed, 0);
  }

  TEST_F(PlayHistory, OverlapCountsOncePerGameAndPerDevice) {
    journal.start(1, "game", "a", "Handheld", base);
    journal.start(2, "game", "a", "Handheld", base + 1s);
    journal.start(3, "game", "b", "TV", base + 2s);
    journal.finish(1, base + 3s);
    journal.finish(2, base + 4s);
    journal.finish(3, base + 5s);
    const auto saved = journal.snapshot(base + 10s);
    ASSERT_TRUE(saved);
    const auto &played = saved->at("game");
    EXPECT_EQ(played.milliseconds, 5000);
    EXPECT_EQ(played.devices.at("a").milliseconds, 4000);
    EXPECT_EQ(played.devices.at("b").milliseconds, 3000);
  }

  TEST_F(PlayHistory, ClearResetsOnlyTheSelectedUuidAndRestartsItsActiveInterval) {
    journal.start(1, "first", "a", "TV", base);
    journal.start(2, "second", "b", "TV", base);
    ASSERT_TRUE(journal.clear("first", base + 3s));
    const auto reset = journal.snapshot(base + 3s);
    ASSERT_TRUE(reset);
    EXPECT_FALSE(reset->contains("first"));
    EXPECT_EQ(reset->at("second").milliseconds, 3000);
    journal.finish(1, base + 4s);
    journal.finish(2, base + 5s);
    const auto saved = journal.snapshot(base + 6s);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->at("first").milliseconds, 1000);
    EXPECT_EQ(saved->at("second").milliseconds, 5000);
  }

  TEST_F(PlayHistory, AnUnreadableJournalIsPreservedAndRetriedWithoutCountingTwice) {
    std::ofstream(file) << "a newer file";
    std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    journal.start(1, "game", "a", "Phone", base);
    journal.finish(1, base + 3s);
    EXPECT_FALSE(journal.snapshot(base + 4s));
    EXPECT_FALSE(journal.clear("game", base + 4s));
    std::string original;
    std::ifstream input(file);
    std::getline(input, original);
    EXPECT_EQ(original, "a newer file");
    std::filesystem::remove(file);
    journal.start(2, "game", "a", "Phone", base + 5s);
    journal.finish(2, base + 6s);
    const auto saved = journal.snapshot(base + 7s);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->at("game").milliseconds, 4000);
  }

  TEST_F(PlayHistory, RetiredTimeStopsBeforeDelayedPersistenceAndForgettingRetiresTheGame) {
    journal.start(1, "game", "a", "TV", base);
    EXPECT_TRUE(journal.retire(1, base + 4s));
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_FALSE(journal.retire(1, base + 30s));
    ASSERT_TRUE(journal.flush());
    const auto read = journal.snapshot(base + 30s);
    ASSERT_TRUE(read);
    EXPECT_EQ(read->at("game").milliseconds, 4000);

    journal.start(2, "game", "a", "TV", base + 31s);
    journal.start(3, "other", "b", "Deck", base + 31s);
    ASSERT_TRUE(journal.forget("game", base + 32s));
    journal.finish(2, base + 38s);
    journal.finish(3, base + 38s);
    const auto remaining = journal.snapshot(base + 40s);
    ASSERT_TRUE(remaining);
    EXPECT_FALSE(remaining->contains("game"));
    EXPECT_EQ(remaining->at("other").milliseconds, 7000);
  }

  TEST_F(PlayHistory, RejectsAnUnrepresentableDateWithoutRewritingTheJournal) {
    std::ofstream(file) << R"({"version":1,"games":{"game":{"milliseconds":1000,"last_streamed":8640000000001,"devices":{}}}})";
    std::filesystem::permissions(file, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    EXPECT_FALSE(journal.snapshot(base));
    EXPECT_FALSE(journal.clear("game", base));
    std::ifstream in(file);
    std::string original;
    std::getline(in, original);
    EXPECT_NE(original.find("8640000000001"), std::string::npos);
  }

  TEST_F(PlayHistory, ACheckpointSurvivesHostInterruptionAndNormalFinishAddsOnlyTheRemainder) {
    play_history::journal_t active {file, 1s};
    const auto started = play_history::clock::now();
    active.start(4, "saved", "device", "TV", started);
    play_history::journal_t reader {file};
    const auto deadline = started + 5s;
    std::optional<play_history::games_t> checkpoint;
    do {
      std::this_thread::sleep_for(50ms);
      checkpoint = reader.snapshot();
    } while ((!checkpoint || !checkpoint->contains("saved")) && play_history::clock::now() < deadline);
    ASSERT_TRUE(checkpoint && checkpoint->contains("saved"));
    EXPECT_GE(checkpoint->at("saved").milliseconds, 1000);
    active.finish(4, started + 10s);
    const auto finished = reader.snapshot();
    ASSERT_TRUE(finished);
    EXPECT_EQ(finished->at("saved").milliseconds, 10000);
  }
}
