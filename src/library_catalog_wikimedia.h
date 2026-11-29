// Public Wikidata item data and individually licensed Commons media. A result
// carries the item/file identity throughout review. Package and browser inputs
// never choose a network origin or an image URL.
#pragma once
#include "library_catalog_art_import.h"
#include <functional>

namespace library_catalog::wikimedia {
  using art_import::record;
  using fetch = std::function<std::string(const std::string &,size_t)>;
  inline const std::string data_api="https://www.wikidata.org/w/api.php?";
  inline const std::string commons_api="https://commons.wikimedia.org/w/api.php?";
  inline constexpr size_t entity_limit=3*1024*1024;

  inline std::string encode(std::string_view input) {
    static constexpr char hex[]="0123456789ABCDEF";
    std::string result;
    for (unsigned char c:input) {
      if (contract::alnum(c) || c=='-' || c=='_' || c=='.' || c=='~') result.push_back(c);
      else {result.push_back('%');result.push_back(hex[c>>4]);result.push_back(hex[c&15]);}
    }
    return result;
  }
  struct unavailable : std::runtime_error { using std::runtime_error::runtime_error; };
  inline bool returned_match(const json &matches,const std::string &id) {
    return std::any_of(matches.begin(),matches.end(),[&](const json &m){return field_text(m,"id")==id;});
  }
  inline bool qid(const std::string &id) {
    return id.size()>=2 && id.size()<=18 && id[0]=='Q' && id[1]!='0' &&
      std::all_of(id.begin()+1,id.end(),contract::digit);
  }
  inline bool image_origin(const std::string &url) {
    if (!url.starts_with("https://upload.wikimedia.org/wikipedia/commons/") &&
        !url.starts_with("https://thumb.wikimedia.org/wikipedia/commons/")) return false;
    if (url.size()>2048 || url.find_first_of("\\?#")!=url.npos || url.find("/../")!=url.npos) return false;
    return std::all_of(url.begin(),url.end(),[](unsigned char c){return c>32 && c<127;});
  }
  inline json api(const fetch &get,const std::string &base,const std::string &query,size_t limit=entity_limit) {
    const auto bytes=get(base+"format=json&formatversion=2&"+query,limit);
    require(!bytes.empty() && bytes.size()<=limit,"The Wikimedia response was empty or too large.");
    const auto result=json::parse(bytes);
    if (!result.is_object() || result.contains("error")) throw unavailable("Wikimedia could not complete the request. Try again later.");
    return result;
  }
  inline json search(const fetch &get,const std::string &query) {
    require(contract::display_text(query,120),"Enter a game title of up to 120 bytes.");
    const auto answer=api(get,data_api,"action=wbsearchentities&language=en&uselang=en&type=item&limit=8&search="+encode(query),192*1024);
    auto rows=json::array();
    for (const auto &item:answer.at("search")) {
      const auto id=field_text(item,"id"),title=field_text(item,"label"),desc=field_text(item,"description");
      if (qid(id) && contract::display_text(title,240)) rows.push_back({{"id",id},{"title",title},
        {"detail",contract::display_text(desc,900)?desc:std::string{}}});
    }
    return rows;
  }
  inline std::vector<json> values(const json &entity,const std::string &property) {
    std::vector<json> result;
    const auto &claims=entity.at("claims");
    if (!claims.contains(property)) return result;
    for (const auto &s:claims.at(property)) {
      if (field_text(s,"rank")=="deprecated") continue;
      const auto snak=s.find("mainsnak");
      if (snak!=s.end() && field_text(*snak,"snaktype")=="value" && snak->contains("datavalue") &&
          snak->at("datavalue").contains("value")) result.push_back(snak->at("datavalue").at("value"));
    }
    return result;
  }
  inline std::string english(const json &obj,const std::string &field,size_t bound) {
    const auto section=obj.find(field);
    if (section==obj.end() || !section->contains("en")) return {};
    const auto value=field_text(section->at("en"),"value");
    return contract::display_text(value,bound)?value:std::string{};
  }
  inline std::string artist_text(std::string raw) {
    // Accept a plain attribution or a simple linked byline. Complex HTML or
    // markup with multiple contributors requires human interpretation.
    if (raw.size()>2048) return {};
    if (raw.starts_with("<a ") && raw.ends_with("</a>")) {
      const auto n=raw.find('>'); if (n==raw.npos) return {};
      raw=raw.substr(n+1,raw.size()-n-5);
    }
    if (raw.find_first_of("<>")!=raw.npos) return {};
    std::string text;
    for (size_t i=0;i<raw.size();) {
      if (raw[i]!='&') {text.push_back(raw[i++]);continue;}
      bool found=false;
      for (const auto &[entity,c]:std::map<std::string,char>{{"&amp;",'&'},{"&quot;",'"'},{"&#39;",'\''},{"&apos;",'\''}}) {
        if (raw.compare(i,entity.size(),entity)==0) {text.push_back(c);i+=entity.size();found=true;break;}
      }
      if (!found) return {};
    }
    if (!contract::display_text(text,400) || text.find_first_not_of(' ')==text.npos) return {};
    return text;
  }
  inline std::optional<json> rights(const json &page) {
    const auto title=field_text(page,"title");
    if (!title.starts_with("File:") || !contract::display_text(title,260) || !page.contains("imageinfo") ||
        !page.at("imageinfo").is_array() || page.at("imageinfo").empty()) return {};
    const auto &info=page.at("imageinfo").front();
    const auto meta=info.find("extmetadata"); if (meta==info.end()) return {};
    const auto get=[&](const char *k) {return meta->contains(k)?field_text(meta->at(k),"value"):std::string{};};
    if (!get("Restrictions").empty() || get("NonFree")=="true") return {};
    const auto by=artist_text(get("Artist")),override=get("Attribution"),attribution=artist_text(override);
    if (by.empty() || (!override.empty() && attribution.empty())) return {};
    auto license=get("LicenseUrl"); if (license.empty()) return {};
    if (license.starts_with("http://")) license.replace(0,7,"https://");
    if (license.back()!='/') license+='/';
    const auto name=get("LicenseShortName");
    bool allowed=name=="CC0" && license=="https://creativecommons.org/publicdomain/zero/1.0/";
    for (const std::string v:{"2.0","2.5","3.0","4.0"}) {
      allowed|=name=="CC BY "+v && license=="https://creativecommons.org/licenses/by/"+v+"/";
      allowed|=name=="CC BY-SA "+v && license=="https://creativecommons.org/licenses/by-sa/"+v+"/";
    }
    if (!allowed) return {};
    auto url=field_text(info,"thumburl");
    // Commons may append these public analytics parameters to a thumbnail.
    // Fetch the same fixed-origin rendition without sending telemetry.
    constexpr std::string_view tracking="?utm_source=commons.wikimedia.org&utm_campaign=imageinfo&utm_content=thumbnail";
    if (url.ends_with(tracking)) url.resize(url.size()-tracking.size());
    const auto mime=field_text(info,"thumbmime").empty()?field_text(info,"mime"):field_text(info,"thumbmime");
    if (!image_origin(url) || (mime!="image/jpeg" && mime!="image/png")) return {};
    return json{{"title",title},{"author",by},{"attribution",attribution},{"license_name",name},{"license_url",license},
      {"source_url","https://commons.wikimedia.org/wiki/"+encode(title)},{"url",url},{"mime",mime}};
  }
  inline record item(const fetch &get,const std::string &id) {
    require(qid(id),"Choose a Wikidata item.");
    const auto data=api(get,data_api,"action=wbgetentities&props=labels%7Cdescriptions%7Cclaims&languages=en&ids="+id);
    const auto &entity=data.at("entities").at(id);
    bool game=false;
    for (const auto &value:values(entity,"P31")) if (value.is_object() && field_text(value,"id")=="Q7889") game=true;
    require(game && field_text(entity,"id")==id,"This Wikidata item is not identified as a video game. Choose another match.");
    record r{id,english(entity,"labels",240)};
    require(!r.title.empty(),"This game has no English title on Wikidata.");
    const auto desc=english(entity,"descriptions",2800);if (!desc.empty()) r.fields["description"]=desc;
    std::map<std::string,std::vector<std::string>> keys;std::set<std::string> ids;
    for (const auto &[property,name]:std::map<std::string,std::string>{{"P136","genres"},{"P178","developer"},{"P123","publisher"},{"P400","platform"}}) {
      for (const auto &value:values(entity,property)) {
        const auto key=value.is_object()?field_text(value,"id"):"";
        if (qid(key) && keys[name].size()<8 && std::find(keys[name].begin(),keys[name].end(),key)==keys[name].end()) {
          keys[name].push_back(key);ids.insert(key);
        }
      }
    }
    if (!ids.empty()) {
      std::string list;
      for (const auto &key:ids) {if (!list.empty()) list+="%7C";list+=key;}
      const auto labels=api(get,data_api,"action=wbgetentities&props=labels&languages=en&ids="+list,256*1024).at("entities");
      for (const auto &[name,refs]:keys) {
        json names=json::array();std::string joined;
        for (const auto &ref:refs) {
          const auto text=labels.contains(ref)?english(labels.at(ref),"labels",80):"";
          if (text.empty()) continue;
          names.push_back(text); if (!joined.empty()) joined+=", ";joined+=text;
        }
        if (name=="genres" && !names.empty()) r.fields[name]=names;
        else if (!joined.empty() && joined.size()<=(name=="platform"?80:240)) r.fields[name]=joined;
      }
    }
    std::map<std::string,std::string> roles;
    for (const auto prop:{"P18","P154"}) for (const auto &value:values(entity,prop)) {
      if (value.is_string() && contract::display_text(value.get_ref<const std::string&>(),250) && roles.size()<6)
        roles.emplace("File:"+value.get<std::string>(),std::string(prop)=="P18"?"hero":"logo");
    }
    if (!roles.empty()) try {
      std::string titles;
      for (const auto &[title,role]:roles) {if (!titles.empty()) titles+="%7C";titles+=encode(title);}
      const auto pages=api(get,commons_api,"action=query&prop=imageinfo&iiprop=url%7Cmime%7Cextmetadata&iiurlwidth=500&titles="+titles,512*1024);
      for (const auto &page:pages.at("query").at("pages")) {
        auto art=rights(page);
        if (art && roles.contains(field_text(page,"title"))) {
          (*art)["role"]=roles.at(field_text(page,"title"));r.images.push_back(std::move(*art));
        }
      }
    } catch (const unavailable &e) { r.media_status=e.what(); }
    return r;
  }
  inline art_import::proposal choose(const fetch &get,const art_import::scope &ctx,const record &r,const json &body) {
    art_import::proposal p;
    p.credit=art_import::credit(ctx,r.id,"Wikidata · "+r.id+" · CC0");
    p.credit["source_url"]="https://www.wikidata.org/wiki/"+r.id;
    p.credit["license_url"]="https://creativecommons.org/publicdomain/zero/1.0/";p.credit["license_name"]="CC0";
    if (body.contains("field")) {
      p.field=label(body.at("field"),32);p.value=art_import::field_value(p.field,r.fields.at(p.field));return p;
    }
    const auto &art=r.images.at(body.at("image_index").get<size_t>());
    p.role=field_text(art,"role");art_import::available_role(ctx,p.role);
    const auto url=field_text(art,"url");require(image_origin(url),"This image is unavailable.");
    p.bytes=get(url,max_package);p.mime=field_text(art,"mime");
    require(!p.bytes.empty() && p.bytes.size()<=max_package,"Choose a smaller Wikimedia image.");
    if (p.mime=="image/png") validate_png(p.bytes);
    else require(p.mime=="image/jpeg" && p.bytes.size()>16 && p.bytes.starts_with("\xff\xd8\xff") &&
                 p.bytes.ends_with("\xff\xd9"),"The Wikimedia image is not a complete JPEG.");
    const auto by=field_text(art,"author"),specified=field_text(art,"attribution");
    p.credit["credit"]=field_text(art,"title")+" · "+by+(specified.empty()||by==specified?"":" · "+specified)+" · "+field_text(art,"license_name")+" · Wikimedia Commons (thumbnail)";
    for (const auto key:{"license_url","license_name","source_url"}) p.credit[key]=art.at(key);
    p.credit["provider_asset_id"]=art.at("title");p.credit["image_digest"]=digest(p.bytes);
    return p;
  }
}
