#include "src/platform/linux/spaces_library.h"
#include <gtest/gtest.h>
#include "src/platform/linux/multiseat_container_host.h"

namespace {
  using namespace multiseat::spaces;
  TEST(SpacesLibrary, IdentityBindsTheSpaceAndBoundedSteamTarget) {
    const auto id = game_identity("Alex_1", "3527290");
    EXPECT_EQ(id, "space.Alex_1.3527290");
    EXPECT_EQ(parse_game_identity(id), (game_identity_t{"Alex_1", "3527290"}));
    EXPECT_TRUE(parse_game_identity("space.Alex_1.big-picture-v1"));
    for (const auto value : {"space.other.0", "space.a.01", "space.a.4294967296", "space.a.-1", "space.a.1;cmd",
                            "space.a.1.extra", "space...1", "space.a./tmp/game", "space.a.1\n"})
      EXPECT_FALSE(parse_game_identity(value)) << value;
    EXPECT_TRUE(game_identity("other/home", "10").empty());
  }
  /**
   * An identity carries the Space and its target, and a target belongs to a
   * launcher family. Encoding one against Steam's grammar alone made every
   * Heroic and Lutris entry come out empty, which a client reads as a library
   * it cannot verify at all.
   */
  TEST(SpacesLibrary, IdentityCarriesEveryLauncherFamilysTarget) {
    for (const auto *target : {"library-v1", "epic.AlanWake2", "gog.1207658924", "amazon.Larch", "id.42"}) {
      const auto id = game_identity("Alex_1", target);
      EXPECT_EQ(id, std::string("space.Alex_1.") + target) << target;
      EXPECT_EQ(parse_game_identity(id), (game_identity_t{"Alex_1", target})) << target;
    }
    // A target no launcher would accept still has no identity.
    for (const auto *target : {"store.Thing", "epic.", "id.", "library-v2", "epic.bad name"})
      EXPECT_TRUE(game_identity("Alex_1", target).empty()) << target;
  }
  /**
   * A scanner lists titles in its own family's grammar. Decoding every library
   * against Steam's would have emptied a Heroic one the moment a game was
   * installed in it.
   */
  TEST(SpacesLibrary, DecodesALibraryInItsOwnFamilysGrammar) {
    using multiseat::runtime_profile_e;
    const auto heroic = decode_library(
      R"({"schema":1,"games":[{"target":"epic.AlanWake2","name":"Alan Wake 2"},{"target":"gog.1207658924","name":"Witcher"}]})",
      runtime_profile_e::heroic);
    ASSERT_TRUE(heroic);
    ASSERT_EQ(heroic->games.size(), 2U);
    EXPECT_EQ(heroic->games[0], (library_game_t{"epic.AlanWake2", "Alan Wake 2"}));

    // The same payload is not a Steam library, and a Steam one is not Heroic's.
    EXPECT_FALSE(decode_library(R"({"schema":1,"games":[{"target":"epic.AlanWake2","name":"Alan Wake 2"}]})"));
    EXPECT_FALSE(decode_library(R"({"schema":1,"games":[{"target":"3527290","name":"PEAK"}]})", runtime_profile_e::heroic));
    // No scanner lists the tile that opens the launcher itself.
    EXPECT_FALSE(decode_library(R"({"schema":1,"games":[{"target":"library-v1","name":"Heroic"}]})", runtime_profile_e::heroic));
    EXPECT_FALSE(decode_library(R"({"schema":1,"games":[{"target":"big-picture-v1","name":"Steam"}]})"));
  }

  TEST(SpacesLibrary, CatalogRequiresUniqueInstalledTitleIdentities) {
    const auto catalog = decode_library(R"({"schema":1,"games":[{"target":"3527290","name":"PEAK"}]})");
    ASSERT_TRUE(catalog);
    EXPECT_TRUE(catalog->available);
    ASSERT_EQ(catalog->games.size(), 1U);
    EXPECT_EQ(catalog->games[0], (library_game_t{"3527290", "PEAK"}));
    for (const auto value : {
        R"({"schema":1,"games":[{"target":"1","name":"A"},{"target":"1","name":"B"}]})",
        R"({"schema":1,"games":[{"target":"1","target":"2","name":"A"}]})",
        R"({"schema":1,"games":[{"target":"1","name":"A\nB"}]})",
        R"({"schema":1,"games":[{"target":"big-picture-v1","name":"Fake Launcher"}]})",
        R"({"schema":1,"games":[{"target":"1","name":"A","path":"/host/private"}]})",
        R"({"schema":1,"games":[],"games":[]})"}) EXPECT_FALSE(decode_library(value)) << value;
  }
  TEST(SpacesLibrary, HostSourceGrantsCannotInspectContainerVolumes) {
    using multiseat::runtime_profile_e;
    for (auto family : {runtime_profile_e::steam,runtime_profile_e::heroic,runtime_profile_e::lutris}) {
      EXPECT_FALSE(has_library(family));
      EXPECT_TRUE(library_scanner(family).empty());
    }
    EXPECT_TRUE(steam_library_scanner().empty());
    EXPECT_TRUE(heroic_library_scanner().empty());
    EXPECT_TRUE(lutris_library_scanner().empty());
  }
}  // namespace
