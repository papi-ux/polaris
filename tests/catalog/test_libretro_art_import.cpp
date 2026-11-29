#include "library_catalog_libretro.h"
#include <gtest/gtest.h>
namespace lr = library_catalog::libretro;
using library_catalog::json;

namespace {
  std::string pack(const json &value) {
    const auto raw = json::to_msgpack(value);
    return {raw.begin(), raw.end()};
  }
  std::string database(const json &rows) {
    std::string entries;
    for (const auto &row : rows) entries += pack(row);
    entries.push_back(char(0xc0));
    const uint64_t offset = 16 + entries.size();
    std::string header("RARCHDB\0",8);
    for (int shift=56; shift>=0; shift-=8) header.push_back(static_cast<char>(offset >> shift));
    return header + entries + pack({{"count",rows.size()}});
  }
  const std::string usa = "Signal: Io (USA) (Rev 1)";
  const std::string eu = "Signal: Io (Europe)";
  const auto rows = json::array({
    {{"name",eu},{"region","Europe"},{"developer","Different Edition"}},
    {{"name",usa},{"region","USA"},{"developer","coAST Works"},{"publisher","iO Press"},{"users",2},{"genre","Puzzle"},
     {"description",usa},{"crc",json::binary({1,2,3,4})}}
  });

  TEST(LibretroEdition, ACollectionReusesOneSystemReadAndRetriesAnUnavailableDatabase) {
    lr::review_databases cache;
    int reads=0;
    const auto input=database(rows);
    const auto &s=*lr::find_system("snes");
    const lr::fetch get=[&](const std::string &,size_t){ ++reads;return input; };
    const auto db=cache.get("same-review",s,get);
    for(int i=0;i<25;++i) {
      const auto current=cache.get("same-review",s,get);
      ASSERT_EQ(current,db);
      EXPECT_EQ(lr::lookup(*current,s,i%2?eu:usa).title,i%2?eu:usa);
    }
    EXPECT_THROW(lr::lookup(*db,s,"Missing Edition"),std::exception);
    EXPECT_EQ(reads,1);
    EXPECT_THROW(cache.get("next-review",s,[&](const auto &,size_t)->std::string{++reads;throw std::runtime_error("offline");}),std::exception);
    EXPECT_NE(cache.get("next-review",s,get),db);
    EXPECT_EQ(reads,3);
    for(const auto id:{"dos","amiga","atari2600"}) {
      const auto *system=lr::find_system(id);
      ASSERT_NE(system,nullptr);
      EXPECT_TRUE(lr::upstream_url(lr::data_path(*system,false)));
      EXPECT_TRUE(lr::upstream_url(lr::box_path(*system,usa,false)));
    }
  }

  TEST(LibretroEdition, LooksUpOnlyTheSelectedSystemAndExactRelease) {
    const auto bytes = database(rows);
    std::vector<std::string> requests;
    const lr::fetch get = [&](const std::string &url,size_t bound){
      requests.push_back(url);
      EXPECT_EQ(url, "https://raw.githubusercontent.com/libretro/libretro-database/master/rdb/Nintendo%20-%20Super%20Nintendo%20Entertainment%20System.rdb");
      EXPECT_EQ(bound,lr::rdb::max_bytes);
      return bytes;
    };
    EXPECT_THROW(lr::lookup(get,"unknown",usa),std::exception);
    EXPECT_TRUE(requests.empty());
    const auto exact = lr::lookup(get,"snes",usa);
    EXPECT_EQ(requests.size(),1u);
    EXPECT_EQ(exact.fields.at("region"),"USA");
    EXPECT_EQ(exact.fields.at("developer"),"coAST Works");
    EXPECT_EQ(exact.fields.at("players"),"2");
    EXPECT_EQ(exact.fields.at("genres"),json::array({"Puzzle"}));
    EXPECT_FALSE(exact.fields.contains("description"));
    EXPECT_EQ(exact.database_digest,library_catalog::digest(bytes));
    const auto detail = lr::details(exact);
    EXPECT_EQ(detail.at("title").get<std::string>(),usa);
    EXPECT_EQ(detail.at("images").at(0).at("role"),"poster");
    EXPECT_EQ(detail.at("images").at(0).at("source_url"),
              "https://github.com/libretro-thumbnails/Nintendo_-_Super_Nintendo_Entertainment_System/blob/master/Named_Boxarts/Signal_%20Io%20%28USA%29%20%28Rev%201%29.png");
    EXPECT_THROW(lr::lookup(get,"snes","Signal: Io"),std::exception);
    EXPECT_THROW(lr::lookup(get,"snes","signal: io (USA) (Rev 1)"),std::exception);
    EXPECT_EQ(lr::lookup(get,"snes",eu).fields.at("developer"),"Different Edition");
  }

  TEST(LibretroEdition, MissingAmbiguousAndUnreadableMediaKeepTheVerifiedFields) {
    auto collision=rows;
    collision.push_back({{"name","Signal? Io (USA) (Rev 1)"},{"region","Another CoVeR"}});
    const auto bytes=database(collision);
    const lr::fetch get=[&](const std::string &,size_t){return bytes;};
    const auto match=lr::lookup(get,"snes",usa);
    EXPECT_TRUE(lr::details(match).at("images").empty());
    EXPECT_EQ(match.fields.at("region"),"USA");
    collision.push_back({{"name",usa},{"region","Contradiction"}});
    EXPECT_THROW(lr::rdb::exact(database(collision),usa),std::exception);
    EXPECT_THROW(lr::rdb::exact(bytes.substr(0,35),usa),std::exception);
    EXPECT_FALSE(lr::upstream_url("https://example.invalid/Nintendo.png"));
    const auto selected=lr::lookup(get,"switch",eu);
    EXPECT_FALSE(selected.has_box_path);
    const library_catalog::art_import::scope ctx={"game","libretro-artwork","Libretro Artwork & Metadata","1.0.0","pin",json::array(),"source"};
    EXPECT_THROW(library_catalog::art_import::available_role(ctx,"hero"),std::exception);
    int reads=0;
    const lr::fetch offline=[&](const std::string &,size_t)->std::string{++reads;throw std::runtime_error("Offline fixture");};
    const auto eligible=lr::lookup(get,"snes",eu);
    EXPECT_EQ(lr::choose(offline,ctx,eligible,{{"field","region"}}).value,"Europe");
    EXPECT_EQ(reads,0);
    EXPECT_THROW(lr::choose(offline,ctx,eligible,{{"image_index",0}}),std::exception);
    EXPECT_EQ(reads,1);
    const lr::fetch incomplete=[](const std::string &,size_t){return std::string("incomplete PNG");};
    EXPECT_THROW(lr::choose(incomplete,ctx,eligible,{{"image_index",0}}),std::exception);
    EXPECT_EQ(lr::choose(offline,ctx,eligible,{{"field","region"}}).value,"Europe");
    EXPECT_THROW(lr::choose(offline,ctx,eligible,{{"field","cmd"}}),std::exception);
    EXPECT_EQ(reads,1);
  }

  TEST(LibretroEdition, PrefillsOnlyTheOwnedRomEditionWithAReviewedSystem) {
    json row={{"name","My miXeD Shelf Title"},{"catalog-source-id","rom-folders"},{"catalog-rom",{{"system","snes"},{"edition",usa},{"file","private"}}}};
    EXPECT_EQ(lr::options(row).at("suggested"),(json{{"system","snes"},{"edition",usa}}));
    row["catalog-rom"]["system"]="custom";
    EXPECT_FALSE(lr::options(row).contains("suggested"));
    row["catalog-rom"]["system"]="snes";
    row["catalog-source-id"]="other";
    EXPECT_FALSE(lr::options(row).contains("suggested"));
    row.erase("catalog-source-id");
    EXPECT_FALSE(lr::options(row).contains("suggested"));
  }
}
