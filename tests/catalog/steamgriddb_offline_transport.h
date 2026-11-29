// Compiled only into the explicitly opted-in acceptance executable. This
// transport never creates a network socket, accepts a URL, or reads a key.
#pragma once
#ifndef POLARIS_CATALOG_SGDB_FIXTURE
#error "The offline SteamGridDB adapter belongs only to a fixture build"
#endif

#include "../../src/library_catalog_online.h"
#include <thread>

namespace library_catalog::offline_artwork {
  inline fs::path directory() {
    const char *configured = std::getenv("POLARIS_CATALOG_SGDB_FIXTURE_DIR");
    require(configured && *configured,"Offline artwork fixture is not configured.");
    fs::path dir{configured};
    require(dir.is_absolute() && dir == dir.lexically_normal() && fs::canonical(dir) == dir,"Invalid offline artwork directory");
    return dir;
  }
  inline std::string mode(const fs::path &dir) {
    auto text = read_catalog_file(dir/"mode",32);
    if (!text.empty() && text.back() == '\n') text.pop_back();
    require(text=="ready" || text=="missing-key" || text=="offline" || text=="rate-limit","Unknown offline artwork fixture mode");
    return text;
  }
  inline bool configured() { return mode(directory()) != "missing-key"; }

  inline std::string original_format(const fs::path &dir, const std::string &stem) {
    const auto file = dir / "images" / (stem + "-format");
    if (!fs::exists(file)) return "png";
    auto value = read_catalog_file(file, 8);
    if (!value.empty() && value.back() == '\n') value.pop_back();
    require(value == "png" || value == "ico" || value == "jpg" || value == "webp", "Invalid offline artwork format");
    return value;
  }

  inline void count(const fs::path &dir, const std::string &operation, const std::string &role) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    const auto file = dir/"counts.json";
    auto counts = fs::exists(file) ? parse(read_catalog_file(file,16384)) : json::object();
    counts[operation] = counts.value(operation,0ULL)+1;
    if (!role.empty()) {
      auto &row=counts["by_role"][role];
      if (row.is_null()) row=json::object();
      row[operation]=row.value(operation,0ULL)+1;
    }
    atomic_write(file,counts.dump());
  }

  inline game_artwork::providers::transport_t transport() {
    using namespace game_artwork::providers;
    return [dir=directory()](const request_t &req,std::uintmax_t limit) -> std::optional<transport_response_t> {
      const std::string role = req.kind ? std::string(game_artwork::kind_name(*req.kind)) : "";
      const auto state=mode(dir);
      auto reply=[&](const std::string &op,const std::function<std::string()> &content)->std::optional<transport_response_t> {
        count(dir,op,role);
        if(state=="offline" || state=="missing-key") return {};
        if(state=="rate-limit") return transport_response_t{429,{},req.url};
        if(op=="full") {
          const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
          while(fs::exists(dir/"hold-full") && std::chrono::steady_clock::now()<until) std::this_thread::sleep_for(std::chrono::milliseconds(20));
          if(fs::exists(dir/"hold-full")) return {};
        }
        std::string bytes;
        try { bytes=content(); }
        catch (const std::runtime_error &) { return transport_response_t{404,{},req.url}; }
        require(bytes.size()<=limit,"Offline image exceeds request bound");
        return transport_response_t{200,{bytes.begin(),bytes.end()},req.url};
      };
      if(req.provider!=game_artwork::provider_e::steamgriddb) return {};
      if(req.operation==operation_e::search && req.requires_authorization &&
         req.url.starts_with("https://www.steamgriddb.com/api/v2/search/autocomplete/")) {
        return reply("search",[]{return json{{"success",true},{"data",json::array({
          {{"id",701},{"name","Fixture edition one"},{"release_year",2001}},{{"id",702},{"name","Fixture edition two"},{"release_year",2002}}})}}.dump();});
      }
      for(unsigned id: {701U,702U}) {
        json assets=json::array();
        for(int n=1;n<=2;++n) {
          const auto stem=std::to_string(id)+"-"+role+"-"+std::to_string(n);
          const std::string cdn="https://cdn.steamgriddb.com/";
          const auto format = original_format(dir,stem);
          const auto full=cdn+stem+"-full."+format, thumb=cdn+stem+"-preview.png";
          const auto mime = format == "ico" ? "image/vnd.microsoft.icon" : format == "jpg" ? "image/jpeg" : "image/"+format;
          assets.push_back({{"id",id*10+n},{"url",full},{"thumb",thumb},{"mime",mime},{"author",{{"name",n==1?"Fixture artist one":"Fixture artist two"}}}});
          if(req.operation==operation_e::download && !req.requires_authorization && (req.url==full || req.url==thumb)) {
            const std::string op=req.url==full?"full":"preview";
            return reply(op,[&]{return read_catalog_file(dir/"images"/(stem+"-"+op+"."+(op=="full" ? format : "png")),limit);});
          }
        }
        if(req.operation==operation_e::list && req.requires_authorization)
          for(const auto &approved:plan_steamgriddb_assets(id)) if(approved.kind==req.kind && approved.url==req.url)
            return reply("list",[&]{return json{{"success",true},{"data",fs::exists(dir/("empty-"+role)) ? json::array() : assets}}.dump();});
      }
      return {};
    };
  }
}
