#include <gtest/gtest.h>
#include "library_catalog_launchbox.h"

namespace lc = library_catalog;
namespace lb = lc::launchbox;
using lc::json;
namespace fs = std::filesystem;

namespace {
  constexpr auto guid = "7026450d-2959-447a-bead-96787039298e";
  const std::string png = lc::decode64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aNd8AAAAASUVORK5CYII=", 1024);
  const std::string valid_png = lc::decode64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAAAAAA6fptVAAAACklEQVR4nGNgAAAAAgABSK+kcQAAAABJRU5ErkJggg==", 1024);
  struct LaunchBox : testing::Test {
    fs::path root;
    std::string access = "test-profile:current-grant";
    lc::art_import::scope scope {"row-revision","launchbox-library","LaunchBox Library","1.0.0",std::string(64,'a'),json::array(),"selected-game"};
    void SetUp() override {
      char name[] = "/tmp/polaris-launchbox-XXXXXX";
      ASSERT_NE(mkdtemp(name), nullptr);
      root = name;
    }
    void TearDown() override { fs::remove_all(root); }
    void write(fs::path path, std::string bytes) {
      fs::create_directories((root/path).parent_path());
      std::ofstream file(root/path,std::ios::binary); file << bytes;
    }
    json open(std::string file="Windows.xml") {
      auto list = lb::open_folder(access,{{"folder",root.string()+"/"}});
      return lb::open_platform(access,{{"folder_token",list.at("folder_token")},{"platform",file}});
    }
    json search(const json &library, const std::string &query) {
      return lb::search(access,scope,{{"library",library.at("library")},{"query",query}});
    }
    json match(const json &found, size_t i=0) {
      return lb::record(access,scope,{{"search",found.at("search")},{"item",found.at("matches").at(i).at("id")}});
    }
  };

  TEST_F(LaunchBox, FolderAndPlatformAreExplicitAndBoundToTheGrant) {
    EXPECT_THROW(lb::open_folder(access,{{"folder",root.string()}}),std::exception);
    write("Data/Platforms/Windows.xml","<LaunchBox/>");
    write("Data/Other.xml","<LaunchBox><Game><Title>Ignored</Title></Game></LaunchBox>");
    fs::create_symlink(root/"Data/Other.xml",root/"Data/Platforms/Other.xml");
    auto list = lb::open_folder(access,{{"folder",root.string()}});
    EXPECT_EQ(list.at("platforms"),json::array({"Windows.xml"}));
    json select {{"folder_token",list.at("folder_token")},{"platform","Windows.xml"}};
    EXPECT_THROW(lb::open_platform("next grant",select),std::exception);
    auto library = lb::open_platform(access,select);
    EXPECT_EQ(library.at("count"),0);
    EXPECT_THROW(lb::search("next grant",scope,{{"library",library.at("library")},{"query","Test"}}),std::exception);
    select["platform"]="../Other.xml";
    EXPECT_THROW(lb::open_platform(access,select),std::exception);
  }

  TEST_F(LaunchBox, EditionsAndTheirPicturesStaySeparate) {
    write("Data/Platforms/Windows.xml",std::string("\xef\xbb\xbf")+R"(<LaunchBox>
      <Game><Title>Isle: Dawn</Title><Platform>Windows</Platform><Version>Gold</Version>
      <ID>)"+guid+R"(</ID><Region>Europe</Region><ApplicationPath>D:\ROMs\Gold Edition.rom</ApplicationPath>
      <Genre>Adventure; Puzzle</Genre><Notes><![CDATA[  Night
      falls. ]]></Notes><Developer>North &amp; West</Developer><Publisher>Lamp</Publisher><MaxPlayers>2</MaxPlayers></Game>
      <Game><Title>Isle: Dawn</Title><Version>First</Version><ApplicationPath>Games\Base Edition.exe</ApplicationPath></Game>
      <AdditionalApplication><Title>Sidecar</Title><CommandLine>ignored</CommandLine></AdditionalApplication></LaunchBox>)");
    write("Images/Windows/Box - Front/Europe/Isle_ Dawn."+std::string(guid)+"-01.PNG",valid_png);
    write("Images/Windows/Clear Logo/GOLD EDITION.png",valid_png);
    write("Images/Windows/Box - Front/Isle_ Dawn-01.png",png);
    write("Images/Windows/Box - Front/Base Edition-1.png",valid_png);
    write("Images/Elsewhere/Box - Front/Gold Edition.png",png);
    fs::create_symlink(root/"Data/Platforms/Windows.xml",root/"Images/Windows/Clear Logo/Gold Edition-02.png");
    const auto lib=open();
    ASSERT_EQ(lib.at("count"),2);
    const auto found=search(lib,"ISLE");
    ASSERT_EQ(found.at("matches").size(),2u);
    EXPECT_NE(found.at("matches")[0].at("detail"),found.at("matches")[1].at("detail"));
    auto gold=match(found),first=match(found,1);
    EXPECT_EQ(gold.at("fields"),json({{"platform","Windows"},{"description","Night falls."},{"developer","North & West"},
      {"publisher","Lamp"},{"players","2"},{"region","Europe"},{"genres",{"Adventure","Puzzle"}}}));
    EXPECT_TRUE(first.at("fields").empty());
    ASSERT_EQ(gold.at("images").size(),2u);
    ASSERT_EQ(first.at("images").size(),1u);
    for (unsigned i=0;i<2;++i) {
      auto p=lb::choose(scope,{{"record",gold.at("record")},{"image_index",i}});
      EXPECT_EQ(p.mime,"image/png");
      EXPECT_EQ(p.bytes,valid_png);
      EXPECT_EQ(p.credit.at("image_digest"),lc::digest(valid_png));
      EXPECT_FALSE(p.credit.contains("source_url"));
    }
    EXPECT_EQ(search(lib,"First").at("matches").size(),1u);
    EXPECT_TRUE(search(lib,"Sidecar").at("matches").empty());
    EXPECT_THROW(lb::record(access,scope,{{"search",found.at("search")},{"item","24"}}),std::exception);
    scope.protected_roles={"poster"};
    EXPECT_THROW(lb::choose(scope,{{"record",gold.at("record")},{"image_index",0u}}),std::exception);
    scope.source_generation="another-game";
    EXPECT_THROW(lb::choose(scope,{{"record",gold.at("record")},{"field","description"}}),std::exception);
  }

  TEST_F(LaunchBox, MissingPicturesAndEmptyRecordsAreUsable) {
    write("Data/Platforms/Linux.xml","<LaunchBox><Game><Title>Just a name</Title><MaxPlayers>0</MaxPlayers></Game></LaunchBox>");
    auto row=match(search(open("Linux.xml"),"Just a name"));
    EXPECT_TRUE(row.at("fields").empty());
    EXPECT_TRUE(row.at("images").empty());
    EXPECT_NE(lc::field_text(row,"media_status").find("No matching"),std::string::npos);
  }

  TEST_F(LaunchBox, WindowsTextEncodingAndEquivalentNames) {
    std::string bytes("\xff\xfe",2);
    for (char c:std::string("<LaunchBox><Game><Title>Wake/:? 2</Title></Game></LaunchBox>")) { bytes+=c;bytes+='\0'; }
    write("Data/Platforms/Arcade.XML",bytes);
    write("Images/Arcade/Fanart - Background/Japan/WAKE_ 2-02.png",valid_png);
    const auto row=match(search(open("Arcade.XML"),"wake"));
    ASSERT_EQ(row.at("images").size(),1u);
    EXPECT_EQ(row.at("images")[0].at("role"),"hero");
    EXPECT_EQ(lb::choose(scope,{{"record",row.at("record")},{"image_index",0u}}).bytes,valid_png);
  }

  TEST_F(LaunchBox, ChangedPicturesAndInvalidPlatformFilesAreRejected) {
    write("Data/Platforms/Windows.xml","<LaunchBox><Game><Title>Game</Title></Game></LaunchBox>");
    write("Images/Windows/Box - Front/Game.png",valid_png);
    auto row=match(search(open(),"Game"));
    const auto art=root/"Images/Windows/Box - Front/Game.png";
    fs::remove(art); fs::create_symlink(root/"Data/Platforms/Windows.xml",art);
    EXPECT_THROW(lb::choose(scope,{{"record",row.at("record")},{"image_index",0u}}),std::exception);
    for (const auto &xml:{"<LaunchBox><Game>","<Other/>","<!DOCTYPE LaunchBox><LaunchBox/>"})
      { write("Data/Platforms/Windows.xml",xml); EXPECT_THROW(open(),std::exception); }
  }

  TEST_F(LaunchBox, ManualValuesAndAnOwnerClearingAFieldSurviveReview) {
    json saved = {{"uuid","example"},{"catalog-publisher","My label"},{"catalog-region","Europe"}};
    EXPECT_FALSE(lc::art_import::launchbox_field_open(saved,"publisher"));
    json edited = saved;
    edited["catalog-region"] = "";
    lc::art_import::preserve_on_edit(edited,json::array({saved}));
    EXPECT_FALSE(lc::art_import::launchbox_field_open(edited,"region"));
    json older_editor = {{"uuid","example"}};
    lc::art_import::preserve_on_edit(older_editor,json::array({edited}));
    EXPECT_FALSE(lc::art_import::launchbox_field_open(older_editor,"region"));
    EXPECT_TRUE(lc::art_import::launchbox_field_open(older_editor,"developer"));
  }
}
