#include "library_catalog_art_batch.h"
#include "library_catalog_wikimedia.h"
#include "library_catalog_libretro.h"
#include <gtest/gtest.h>
#include <chrono>
#include <fstream>
namespace cat = library_catalog;
namespace art = cat::art_import;
namespace wiki = cat::wikimedia;
using cat::json;
namespace {
  const std::string first = "aa111111-2222-4333-8444-555555555555";
  const std::string second = "bb111111-2222-4333-8444-555555555555";
  const std::string png64 = "iVBORw0KGgoAAAANSUhEUgAAAEsAAAAZCAIAAAD2akRBAAAAu0lEQVR4nN3P2wmAMAxA0WzlQP67gbPoqBYEKbWPvNomhaBoobkHrvPet2PVCTp4X9NTOvHCE+KPleYTwf/XAhNboHTgdxIF1I/dzb8/FbpGZsszQqfIUnNe6A5ZqS0KHSHrnTWhC2SzsCE0jsS0tYVmkcgqlNAgEt+DFZpCkkoIQiNIagNNOB3J2E4WTkTy9nKEU5DsjUzhYKRkF184DCncIhIOQMrvlwq7IlVuVhB2QmrdqSNURyre9gA3c7EqCHgBjAAAAABJRU5ErkJggg==";
  class SelectedArt : public ::testing::Test {
   protected:
    cat::fs::path path, apps;
    std::unique_ptr<cat::registry> registry;
    json original;
    void SetUp() override {
      path = cat::fs::temp_directory_path()/("selected-game-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      ASSERT_TRUE(cat::fs::create_directory(path));
      apps=path/"apps.json";
      original={{"env",{{"PLAYER_CASE","miX"}}},{"apps",json::array({
        {{"uuid",first},{"name","Echo of Io"},{"cmd","saved first route"},{"image-path","my-poster.png"},{"catalog-region","My Shelf"}},
        {{"uuid",second},{"name","Echo of Io"},{"cmd","saved second route"},{"catalog-launch",{{"action","open-desktop-entry"},{"target","local.fixture.Desktop"}}}},
        {{"uuid","cc111111-2222-4333-8444-555555555555"},{"name","Another game"},{"cmd","control"}}})}};
      cat::atomic_write(apps,original.dump());
      registry=std::make_unique<cat::registry>(apps,path/"unused-reference.json");
    }
    void TearDown() override { std::error_code error;cat::fs::remove_all(path,error); }
    json saved() const { return cat::parse(cat::read_bytes(apps,cat::max_state)); }
    void install(const std::string &id) {
      const auto raw=cat::read_bytes(cat::fs::path(CATALOG_ASSETS)/(id+".json"),cat::max_package);
      registry->change({{"action","install"},{"id",id},{"revision",registry->snapshot()->revision},
        {"file",cat::media_base64(raw)},{"pin",cat::digest(raw)},{"confirmed",cat::digest(raw)}});
    }
    void change(const std::string &action,const std::string &id) {
      registry->change({{"action",action},{"revision",registry->snapshot()->revision},{"id",id}});
    }
    cat::media_view view(const json &row) const {
      return cat::read_media(path,*registry->snapshot(),row.at("uuid"),row.at("name"),false,{});
    }
    json binding(const json &row,const std::string &id) const {
      auto b=art::status(*registry->snapshot(),row,view(row));
      b["uuid"]=row.at("uuid");b["provider"]=id;b["package_digest"]=registry->snapshot()->packages.at(id).info.at("digest");
      return b;
    }
    art::scope authorize(const json &b,const json &row) const {
      return art::authorize(b,*registry->snapshot(),row,view(row),apps);
    }
  };

  TEST_F(SelectedArt, CollectionReviewTreatsTheGenericBoxAsMissingAndProtectsPersonalPaths) {
    auto row = original.at("apps").at(0);
    auto is_protected = [&](const std::string &image) {
      row["image-path"] = image;
      const auto value = art::status(*registry->snapshot(),row,view(row),"/fixture/assets/box.png");
      const auto &roles = value.at("protected_roles");
      return std::find(roles.begin(),roles.end(),"poster") != roles.end();
    };
    EXPECT_FALSE(is_protected("box.png"));
    EXPECT_FALSE(is_protected("./box.png"));
    EXPECT_FALSE(is_protected("/fixture/assets/box.png"));
    EXPECT_TRUE(is_protected("/my-art/box.png"));
    EXPECT_TRUE(is_protected("missing-personal.png"));
  }

  TEST_F(SelectedArt, CollectionSavesOnlyNamedChoicesWithFreshUUIDAccessAndRevisions) {
    const std::string id="es-de-library";
    install(id); change("grant",id);
    auto data=saved();
    auto &row=data["apps"][1];
    auto b=binding(row,id);b["batch"]=first;
    const auto ctx=authorize(b,row);
    const auto key=art::batch::review_key(ctx,b);
    art::batch::choices choices;
    const json record={{"record_title","coAST Game"},{"record_id",std::string(64,'f')}};
    auto proposed=[&](json pick) {
      auto request=record; request.update(pick);
      return choices.put(key,art::local_choice(ctx,request)).at("review");
    };
    const auto region=proposed({{"field","region"},{"value","PAL"}});
    const auto developer=proposed({{"field","developer"},{"value","coAST Studio"}});
    const auto poster=proposed({{"role","poster"},{"image",png64}});
    const auto picked=json::array({region,poster});
    EXPECT_THROW(choices.selected(art::batch::review_key(authorize(binding(data["apps"][0],id),data["apps"][0]),b),picked),std::exception);
    EXPECT_THROW(choices.selected(key,json::array({region,region})),std::exception);
    EXPECT_THROW(choices.selected(key,json::array({developer,"unknown"})),std::exception);
    const auto result=art::batch::apply(ctx,row,view(row).manifest.at("assets"),choices.selected(key,picked),[&](const auto &p){
      cat::write_media_role(path,second,*game_artwork::parse_kind(p.role),cat::media_image{p.bytes,p.mime,p.credit});
    });
    cat::atomic_write(apps,data.dump(),cat::write_target::saved_library);
    EXPECT_EQ(result.at("fields"),json::array({"region"}));
    EXPECT_EQ(result.at("roles"),json::array({"poster"}));
    EXPECT_TRUE(result.at("errors").empty());
    const auto fresh=saved();
    EXPECT_EQ(fresh.at("apps").at(0),original.at("apps").at(0));EXPECT_EQ(fresh.at("apps").at(2),original.at("apps").at(2));
    EXPECT_EQ(fresh.at("apps").at(1).at("catalog-region"),"PAL");
    EXPECT_FALSE(fresh.at("apps").at(1).contains("catalog-developer"));
    EXPECT_EQ(fresh.at("apps").at(1).at("catalog-launch"),original.at("apps").at(1).at("catalog-launch"));
    EXPECT_TRUE(view(fresh.at("apps").at(1)).manifest.at("assets").contains("poster"));
    const auto status=art::status(*registry->snapshot(),fresh.at("apps").at(1),view(fresh.at("apps").at(1)));
    EXPECT_EQ(status.at("role_digests").at("poster").get<std::string>(),cat::digest(cat::decode64(png64,cat::max_package)));
    EXPECT_THROW(authorize(b,fresh.at("apps").at(1)),std::exception);
    const auto now=binding(row,id); const auto fresh_ctx=authorize(now,row);
    EXPECT_THROW(choices.selected(art::batch::review_key(fresh_ctx,b),picked),std::exception);
    EXPECT_THROW(art::batch::apply(fresh_ctx,row,view(row).manifest.at("assets"),choices.selected(key,picked),[](const auto &){}),std::exception);
    change("revoke",id);
    EXPECT_THROW(authorize(now,row),std::exception);
    EXPECT_EQ(saved(),fresh);
  }

  TEST_F(SelectedArt, PosterSweepKeepsOriginalKeyOnlyAccessAndRechecksAnInstalledGrant) {
    cat::state s;
    json key_only={{"id",""},{"revision",s.revision}};
    EXPECT_TRUE(art::batch::sweep_access_current(s,key_only));
    cat::package grid;
    grid.info={{"provider","steamgriddb"},{"digest","pin"},{"compatible",true},{"trust","repository"}};
    s.packages.emplace("posters",grid);
    json binding={{"id","posters"},{"digest","pin"},{"revision",s.revision}};
    EXPECT_FALSE(art::batch::sweep_access_current(s,key_only));
    EXPECT_FALSE(art::batch::sweep_access_current(s,binding));
    s.packages.at("posters").granted=true;
    EXPECT_TRUE(art::batch::sweep_access_current(s,binding));
    ++s.revision;
    EXPECT_FALSE(art::batch::sweep_access_current(s,binding));
    binding["revision"]=s.revision;s.packages.at("posters").granted=false;
    EXPECT_FALSE(art::batch::sweep_access_current(s,binding));
  }

  TEST_F(SelectedArt, FullCollectionCacheRetainsTheFirstApprovalAndReusesExplicitlyReleasedSpace) {
    art::batch::choices choices;
    art::proposal p;
    p.field="developer";p.value="Studio";p.credit={{"credit","Fixture"}};
    const auto first=choices.put("game-0",p).at("review");
    for(int i=1;i<128;i++) choices.put("game-"+std::to_string(i),p);
    for(int i=128;i<150;i++) EXPECT_THROW(choices.put("game-"+std::to_string(i),p),std::exception);
    EXPECT_EQ(choices.selected("game-0",json::array({first})).at(0).value,"Studio");
    choices.release("game-0");EXPECT_THROW(choices.selected("game-0",json::array({first})),std::exception);
    EXPECT_TRUE(choices.put("game-149",p).contains("expires_in_ms"));
    art::batch::choices images;
    art::proposal image;image.role="poster";image.mime="image/png";image.bytes.assign(768*1024,'x');
    const auto initial=images.put("poster-0",image).at("review");
    for(int i=1;i<64;i++) images.put("poster-"+std::to_string(i),image);
    EXPECT_THROW(images.put("poster-64",image),std::exception);
    EXPECT_EQ(images.selected("poster-0",json::array({initial})).at(0).bytes.size(),768u*1024);
    images.release("poster-1");EXPECT_TRUE(images.put("poster-64",image).contains("review"));
  }

  TEST_F(SelectedArt, CollectionImageFailureLeavesOnlyTheSuccessfulFieldsAndCanBeReviewedAgain) {
    const std::string id="es-de-library";
    install(id);change("grant",id);
    auto row=original.at("apps").at(1);
    const auto ctx=authorize(binding(row,id),row);
    json local={{"record_title","Synthetic"},{"record_id",std::string(64,'b')}};
    auto field=local;field.update(json{{"field","description"},{"value","Fixture description."}});
    auto image=local;image.update(json{{"role","poster"},{"image",png64}});
    const auto result=art::batch::apply(ctx,row,json::object(),{art::local_choice(ctx,field),art::local_choice(ctx,image)},
      [](const auto &){throw std::runtime_error("Synthetic storage failure");});
    EXPECT_EQ(result.at("fields"),json::array({"description"}));
    EXPECT_TRUE(result.at("roles").empty());EXPECT_EQ(result.at("errors").at(0).at("choice"),"poster");
    EXPECT_FALSE(art::batch::missing_field(row,"description"));EXPECT_TRUE(art::batch::missing_role(json::object(),"poster"));
  }

  TEST_F(SelectedArt, LibretroApplyProtectsNamesakesPosterRemovalAndRevocation) {
    namespace lr = cat::libretro;
    const auto id = "libretro-artwork";
    const auto protected_row=original.at("apps").at(0), selected=original.at("apps").at(1);
    install(id);
    EXPECT_THROW(authorize(binding(selected,id),selected),std::exception);
    change("grant",id);
    const auto ctx=authorize(binding(selected,id),selected), other=authorize(binding(protected_row,id),protected_row);
    const lr::edition record{"snes","Signal (USA)","database-sha",{{"developer","coAST Works"}},true};
    int requests=0;
    const lr::fetch get=[&](const std::string &url,size_t){
      EXPECT_TRUE(lr::upstream_url(url)); ++requests; return cat::decode64(png64,cat::max_package);
    };
    art::reviews<art::proposal> receipts;
    const auto field=lr::choose(get,ctx,record,{{"field","developer"}});
    EXPECT_EQ(requests,0);
    const auto token=receipts.add(ctx.fingerprint,field);
    EXPECT_THROW(receipts.get(other.fingerprint,token),std::exception);
    EXPECT_EQ(saved(),original);
    const json picture={{"image_index",0}};
    EXPECT_THROW(lr::choose(get,other,record,picture),std::exception);
    EXPECT_EQ(requests,0);
    auto doc=saved();
    art::save_field(doc["apps"][1],receipts.get(ctx.fingerprint,token));
    cat::atomic_write(apps,doc.dump(),cat::write_target::saved_library);
    const auto fresh=saved();
    EXPECT_EQ(fresh.at("apps").at(0),protected_row);
    const auto updated=fresh.at("apps").at(1);
    EXPECT_EQ(updated.at("catalog-developer"),"coAST Works");
    EXPECT_EQ(art::field_credits(updated).at("developer").at("license_name"),"CC BY-SA 4.0");
    auto comparable=fresh;
    comparable["apps"][1].erase("catalog-developer"); comparable["apps"][1].erase("catalog-info-credits");
    EXPECT_EQ(comparable,original);
    const auto next=authorize(binding(updated,id),updated);
    EXPECT_THROW(receipts.get(next.fingerprint,token),std::exception);
    const auto image=lr::choose(get,next,record,picture);
    EXPECT_EQ(requests,1); EXPECT_FALSE(image.credit.contains("license_name"));
    EXPECT_EQ(image.credit.at("credit").get<std::string>(),"Original box art · Libretro Thumbnails · Nintendo - Super Nintendo Entertainment System · Signal (USA)");
    cat::write_media_role(path,second,game_artwork::kind_e::poster,cat::media_image{image.bytes,image.mime,image.credit});
    const auto visible=view(updated);
    ASSERT_TRUE(visible.manifest.at("assets").contains("poster"));
    EXPECT_EQ(visible.manifest.at("assets").at("poster").at("source_url"),image.credit.at("source_url"));
    EXPECT_THROW(lr::choose(get,authorize(binding(updated,id),updated),record,picture),std::exception);
    EXPECT_EQ(requests,1);
    change("revoke",id);
    EXPECT_THROW(authorize(binding(updated,id),updated),std::exception);
    auto current=cat::current_media_image(*registry->snapshot(),view(updated),"poster");
    ASSERT_TRUE(current); EXPECT_EQ(current->bytes,image.bytes); EXPECT_EQ(saved(),fresh);
    change("grant",id);
    EXPECT_TRUE(game_artwork::remove_downloaded_artwork(path,second));
    EXPECT_THROW(authorize(binding(updated,id),updated),std::exception);
    EXPECT_EQ(saved(),fresh);
  }

  TEST_F(SelectedArt, ExplicitFieldIsBoundToOneSavedEditionAndFreshRead) {
    const auto id="es-de-library";
    const auto row=original.at("apps").at(1),other=original.at("apps").at(0);
    install(id);
    EXPECT_TRUE(art::status(*registry->snapshot(),row,view(row)).at("providers").empty());
    EXPECT_THROW(authorize(binding(row,id),row),std::exception);
    change("grant",id);
    ASSERT_EQ(registry->snapshot()->packages.size(),1u);
    art::reviews<art::proposal> previews;
    const auto b=binding(row,id);const auto ctx=authorize(b,row);
    const auto choice=art::local_choice(ctx,{{"field","developer"},{"value","iO Games"},{"record_title","Echo of Io"},
      {"record_id",cat::digest("one local record")}});
    const auto token=previews.add(ctx.fingerprint,choice);
    EXPECT_EQ(art::preview(choice,token).at("value"),"iO Games");
    EXPECT_EQ(saved(),original);
    EXPECT_THROW(previews.get(authorize(binding(other,id),other).fingerprint,token),std::exception);
    EXPECT_THROW(art::available_role(authorize(binding(other,id),other),"poster"),std::exception);
    auto data=saved();art::save_field(data["apps"][1],previews.get(authorize(b,data.at("apps").at(1)).fingerprint,token));
    cat::atomic_write(apps,data.dump(),cat::write_target::saved_library);
    auto fresh=saved();auto &new_row=fresh.at("apps").at(1);
    EXPECT_EQ(cat::saved_metadata(new_row).at("developer"),"iO Games");
    EXPECT_EQ(art::field_credits(new_row).at("developer").at("provider_id"),id);
    EXPECT_THROW(authorize(b,new_row),std::exception);
    const auto advanced=authorize(binding(new_row,id),new_row);
    EXPECT_EQ(ctx.source_generation,advanced.source_generation);
    EXPECT_NE(ctx.fingerprint,advanced.fingerprint);
    EXPECT_THROW(previews.get(advanced.fingerprint,token),std::exception);
    change("revoke",id);
    auto after=art::status(*registry->snapshot(),new_row,view(new_row));
    EXPECT_TRUE(after.at("providers").empty()); EXPECT_EQ(after.at("fields").at("developer"),"iO Games");
    EXPECT_THROW(authorize(binding(new_row,id),new_row),std::exception);
    auto old_editor=row;
    old_editor["catalog-region"]="New region";
    art::preserve_on_edit(old_editor,fresh.at("apps"));
    EXPECT_EQ(old_editor.at("catalog-developer"),"iO Games");
    EXPECT_EQ(art::field_credits(old_editor).at("developer").at("provider_id"),id);
    old_editor["catalog-developer"]="Player-entered studio";
    art::preserve_on_edit(old_editor,fresh.at("apps"));
    EXPECT_FALSE(old_editor.contains("catalog-info-credits"));
    new_row["catalog-developer"]="My manual edit";
    EXPECT_TRUE(art::field_credits(new_row).empty());
    new_row.erase("catalog-developer");new_row.erase("catalog-info-credits");
    EXPECT_EQ(fresh,original);
  }

  TEST_F(SelectedArt, ManualArtRemovalAndGrantedImageRoundTrip) {
    const auto id="es-de-library";const auto row=original.at("apps").at(1);
    install(id);change("grant",id);
    const auto ctx=authorize(binding(row,id),row);
    auto input=json{{"role","hero"},{"image",png64},{"record_title","Echo of Io"},{"record_id",cat::digest("media row")}};
    auto choice=art::local_choice(ctx,input);const auto published=art::preview(choice,"preview");
    EXPECT_EQ(published.at("image"),png64);
    EXPECT_TRUE(view(row).manifest.at("assets").empty());
    cat::write_media_role(path,second,game_artwork::kind_e::hero,cat::media_image{choice.bytes,choice.mime,choice.credit});
    EXPECT_THROW(art::available_role(authorize(binding(row,id),row),"hero"),std::exception);
    change("revoke",id);
    const auto current=view(row);
    const auto image=cat::current_media_image(*registry->snapshot(),current,"hero");
    ASSERT_TRUE(image);EXPECT_EQ(image->bytes,choice.bytes);
    EXPECT_EQ(current.manifest.at("assets").at("hero").at("credit"),choice.credit.at("credit"));
    EXPECT_TRUE(view(original.at("apps").at(0)).manifest.at("assets").empty());
    change("grant",id);
    EXPECT_TRUE(game_artwork::remove_downloaded_artwork(path,second));
    EXPECT_FALSE(view(row).lookup);
    EXPECT_THROW(authorize(binding(row,id),row),std::exception);
    EXPECT_EQ(saved(),original);
  }

  TEST_F(SelectedArt, ReviewedFieldCannotReplaceRouteAndUnreadableImageIsRefused) {
    const auto row=original.at("apps").at(1);
    install("es-de-library");change("grant","es-de-library");
    const auto ctx=authorize(binding(row,"es-de-library"),row);
    const json identity={{"record_title","Echo"},{"record_id",cat::digest("row")}};
    auto choice=identity;choice.update({{"field","cmd"},{"value","unselected"}});EXPECT_THROW(art::local_choice(ctx,choice),std::exception);
    choice=identity;choice.update({{"role","logo"},{"image","ZW1wdHk="}});EXPECT_THROW(art::local_choice(ctx,choice),std::exception);
    EXPECT_EQ(saved(),original);
  }
  json statement(json value) { return {{"rank","normal"},{"mainsnak",{{"snaktype","value"},{"datavalue",{{"value",std::move(value)}}}}}}; }
  json commons_info() {
    return {{"title","File:Fixture screenshot.png"},{"imageinfo",json::array({{
      {"thumburl","https://upload.wikimedia.org/wikipedia/commons/thumb/a/aa/Fixture.png/500px-Fixture.png"},
      {"mime","image/png"},{"extmetadata",{
        {"Artist",{{"value","<a href=\"/wiki/User:Fixture\">A. Artist</a>"}}},
        {"LicenseShortName",{{"value","CC BY-SA 4.0"}}},{"LicenseUrl",{{"value","https://creativecommons.org/licenses/by-sa/4.0/"}}}}}
    }})}};
  }
  TEST_F(SelectedArt, SelectedWikidataGameAndLicensedImageKeepCreditAfterRevocation) {
    const auto row=original.at("apps").at(1);
    install("wikimedia");change("grant","wikimedia");
    const auto ctx=authorize(binding(row,"wikimedia"),row);
    std::vector<std::string> requests;
    wiki::fetch get=[&](const std::string &url,size_t) {
      requests.push_back(url);
      if (url.find("action=wbsearchentities")!=url.npos) return json{{"search",json::array({{{"id","Q123"},{"label","Echo of Io"},{"description","video game"}}})}}.dump();
      if (url.starts_with(wiki::data_api)) {
        json item={{"id","Q123"},{"labels",{{"en",{{"value","Echo of Io"}}}}},{"descriptions",{{"en",{{"value","A synthetic lunar game"}}}}},
          {"claims",{{"P31",json::array({statement({{"id","Q7889"}})})},{"P18",json::array({statement("Fixture screenshot.png")})}}}};
        return json{{"entities",{{"Q123",item}}}}.dump();
      }
      if (url.starts_with(wiki::commons_api)) return json{{"query",{{"pages",json::array({commons_info()})}}}}.dump();
      if (!wiki::image_origin(url)) throw std::runtime_error("unexpected URL");
      return cat::decode64(png64,cat::max_package);
    };
    EXPECT_TRUE(requests.empty());
    const auto matches=wiki::search(get,"Echo of Io");EXPECT_TRUE(wiki::returned_match(matches,"Q123"));EXPECT_FALSE(wiki::returned_match(matches,"Q999"));
    const auto rec=wiki::item(get,"Q123");ASSERT_EQ(rec.images.size(),1u);ASSERT_EQ(requests.size(),3u);
    const auto meta=wiki::choose(get,ctx,rec,{{"field","description"}});EXPECT_EQ(meta.value,"A synthetic lunar game");EXPECT_EQ(requests.size(),3u);
    auto updated=saved();
    art::save_field(updated["apps"][1],meta);
    cat::atomic_write(apps,updated.dump(),cat::write_target::saved_library);
    const auto edited=saved().at("apps").at(1);
    EXPECT_EQ(art::field_credits(edited).at("description").at("license_name"),"CC0");
    EXPECT_EQ(cat::saved_metadata(edited).at("description"),meta.value);
    const auto next=authorize(binding(edited,"wikimedia"),edited);
    EXPECT_EQ(next.source_generation,ctx.source_generation);
    art::reviews<art::record> records;
    const auto selected=records.add(ctx.source_generation,rec);
    const auto reusable=records.get(next.source_generation,selected);
    const auto pic=wiki::choose(get,next,reusable,{{"image_index",0}});EXPECT_EQ(requests.size(),4u);
    cat::write_media_role(path,second,game_artwork::kind_e::hero,cat::media_image{pic.bytes,pic.mime,pic.credit});
    change("revoke","wikimedia");
    const auto manifest=view(row).manifest.at("assets").at("hero");
    EXPECT_EQ(manifest.at("credit"),pic.credit.at("credit")); EXPECT_EQ(manifest.at("license_url"),"https://creativecommons.org/licenses/by-sa/4.0/");
    EXPECT_EQ(manifest.at("source_url"),"https://commons.wikimedia.org/wiki/File%3AFixture%20screenshot.png");
    EXPECT_EQ(cat::digest(cat::current_media_image(*registry->snapshot(),view(row),"hero")->bytes),pic.credit.at("image_digest").get<std::string>());
    auto checked=saved();
    checked["apps"][1].erase("catalog-description");checked["apps"][1].erase("catalog-info-credits");
    EXPECT_EQ(checked,original);
    change("grant","wikimedia");
    EXPECT_THROW(records.get(authorize(binding(edited,"wikimedia"),edited).source_generation,selected),std::exception);
  }
  TEST(WikimediaSelection, OptionalCommonsFailureKeepsVerifiedFieldsButRevocationStopsTheRequest) {
    const auto item=json{{"id","Q123"},{"labels",{{"en",{{"value","Fixture"}}}}},{"descriptions",{{"en",{{"value","A local fixture"}}}}},
      {"claims",{{"P31",json::array({statement({{"id","Q7889"}})})},{"P18",json::array({statement("Fixture.png")})}}}};
    auto blocked=[&](bool revoked) -> wiki::fetch {
      return [&,revoked](const std::string &url,size_t) -> std::string {
        if (url.starts_with(wiki::data_api)) return json{{"entities",{{"Q123",item}}}}.dump();
        if (revoked) throw std::invalid_argument("access was revoked");
        throw wiki::unavailable("Wikimedia is limiting requests. Try again later.");
      };
    };
    const auto metadata=wiki::item(blocked(false),"Q123");
    EXPECT_EQ(metadata.fields.at("description"),"A local fixture");
    EXPECT_TRUE(metadata.images.empty());
    EXPECT_NE(metadata.media_status.find("limiting requests"),std::string::npos);
    EXPECT_THROW(wiki::item(blocked(true),"Q123"),std::invalid_argument);
  }
  TEST(WikimediaSelection, AvailableRightsAndItemTypeAreRequired) {
    auto page=commons_info();ASSERT_TRUE(wiki::rights(page));
    auto &url=page.at("imageinfo").at(0).at("thumburl");
    const auto canonical=url.get<std::string>();
    url=canonical+"?utm_source=commons.wikimedia.org&utm_campaign=imageinfo&utm_content=thumbnail";
    ASSERT_TRUE(wiki::rights(page));EXPECT_EQ(wiki::rights(page)->at("url"),canonical);
    url=canonical+"?unrecognized=1";EXPECT_FALSE(wiki::rights(page));url=canonical;
    auto &meta=page.at("imageinfo").at(0).at("extmetadata");
    meta["Restrictions"]["value"]="trademark";EXPECT_FALSE(wiki::rights(page));meta.erase("Restrictions");
    meta["LicenseUrl"]["value"]="";EXPECT_FALSE(wiki::rights(page));
    page=commons_info();page.at("imageinfo").at(0)["thumburl"]="https://example.invalid/image.png";EXPECT_FALSE(wiki::rights(page));
    page=commons_info();page.at("imageinfo").at(0).at("extmetadata")["Artist"]["value"]="";EXPECT_FALSE(wiki::rights(page));
    wiki::fetch film=[](const auto &,size_t) {
      return json{{"entities",{{"Q33",{{"id","Q33"},{"claims",{{"P31",json::array({statement({{"id","Q11424"}})})}}}}}}}}.dump();
    };
    EXPECT_THROW(wiki::item(film,"Q33"),std::exception);
  }
}
