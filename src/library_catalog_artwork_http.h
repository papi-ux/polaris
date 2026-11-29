#pragma once
#include "library_catalog.h"
#include <curl/curl.h>
#include <memory>

namespace library_catalog::artwork_http {
  struct response { CURLcode transfer; long status; std::string bytes; curl_off_t retry_after = 0; };
  // Callers construct and check the URL against their own fixed service.
  inline response read(const std::string &url, size_t limit, long timeout_ms) {
    using easy_ptr=std::unique_ptr<CURL,decltype(&curl_easy_cleanup)>;
    easy_ptr client(curl_easy_init(),curl_easy_cleanup);
    require(bool(client),"The HTTPS client is unavailable.");
    struct sink {std::string bytes;size_t limit;} output{{},limit};
    const auto receive=+[](char *buffer,size_t size,size_t count,void *opaque) -> size_t {
      auto &out=*static_cast<sink*>(opaque);
      if (size && count>(out.limit-out.bytes.size())/size) return 0;
      const size_t n=size*count;
      try {out.bytes.append(buffer,n);} catch (...) {return 0;}
      return n;
    };
    auto *c=client.get();
    curl_easy_setopt(c,CURLOPT_URL,url.c_str());
    curl_easy_setopt(c,CURLOPT_USERAGENT,"Polaris/1.5 (https://github.com/papi-ux/polaris; player-requested game artwork)");
    curl_easy_setopt(c,CURLOPT_SSL_VERIFYPEER,1L);curl_easy_setopt(c,CURLOPT_SSL_VERIFYHOST,2L);
    curl_easy_setopt(c,CURLOPT_FOLLOWLOCATION,0L);curl_easy_setopt(c,CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(c,CURLOPT_TIMEOUT_MS,timeout_ms);curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT_MS,std::min(3500L,timeout_ms));
    curl_easy_setopt(c,CURLOPT_ACCEPT_ENCODING,"");
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,receive);curl_easy_setopt(c,CURLOPT_WRITEDATA,&output);
    const auto rc=curl_easy_perform(c);
    long status=0;curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
    curl_off_t retry_after=0;
#if LIBCURL_VERSION_NUM >= 0x074200
    curl_easy_getinfo(c,CURLINFO_RETRY_AFTER,&retry_after);
#endif
    return {rc, status, std::move(output.bytes),retry_after};
  }
}
