// HTTPS GET for a static index or its content-addressed child. The caller supplies a validated
// address, not request headers, credentials or an arbitrary package URL.
#pragma once

#include <curl/curl.h>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>

namespace library_catalog::community {
  inline std::string get_https(const std::string &url, size_t limit, const std::function<bool()> &cancelled = {},
                               const char *test_ca = nullptr) {
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> handle(curl_easy_init(),curl_easy_cleanup);
    if (!handle) throw std::runtime_error("The host could not open an HTTPS connection.");
    struct response {
      size_t limit;
      std::string bytes;
      bool exceeded = false;
    } out{limit,{}};
    const auto write = +[](char *data, size_t size, size_t count, void *ctx) -> size_t {
      auto &out = *static_cast<response *>(ctx);
      if (size && count > (out.limit - out.bytes.size()) / size) { out.exceeded = true; return 0; }
      const auto n = size * count;
      try { out.bytes.append(data,n); } catch (...) { return 0; }
      return n;
    };
    const auto progress = +[](void *ctx,curl_off_t,curl_off_t,curl_off_t,curl_off_t) -> int {
      const auto &stop = *static_cast<const std::function<bool()> *>(ctx);
      return stop && stop();
    };
    const auto set = [&](CURLoption option, auto value) {
      if (curl_easy_setopt(handle.get(),option,value) != CURLE_OK)
        throw std::runtime_error("The host could not configure a verified HTTPS connection.");
    };
    set(CURLOPT_URL,url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
    set(CURLOPT_PROTOCOLS_STR,"https");
#else
    set(CURLOPT_PROTOCOLS,static_cast<long>(CURLPROTO_HTTPS));
#endif
    set(CURLOPT_FOLLOWLOCATION,0L);
    set(CURLOPT_PROXY,"");
    set(CURLOPT_NETRC,static_cast<long>(CURL_NETRC_IGNORED));
    set(CURLOPT_SSL_VERIFYPEER,1L);
    set(CURLOPT_SSL_VERIFYHOST,2L);
    if (test_ca) set(CURLOPT_CAINFO,test_ca);
    set(CURLOPT_CONNECTTIMEOUT_MS,3500L);
    set(CURLOPT_TIMEOUT_MS,8000L);
    set(CURLOPT_NOSIGNAL,1L);
    set(CURLOPT_MAXFILESIZE_LARGE,static_cast<curl_off_t>(limit));
    set(CURLOPT_WRITEFUNCTION,write);
    set(CURLOPT_WRITEDATA,&out);
    set(CURLOPT_NOPROGRESS,0L);
    set(CURLOPT_XFERINFOFUNCTION,progress);
    set(CURLOPT_XFERINFODATA,&cancelled);
    const auto result = curl_easy_perform(handle.get());
    if (out.exceeded || result == CURLE_FILESIZE_EXCEEDED)
      throw std::invalid_argument("The repository response exceeds the allowed size.");
    if (result == CURLE_PEER_FAILED_VERIFICATION || result == CURLE_SSL_CACERT_BADFILE)
      throw std::invalid_argument("The host could not verify this repository's HTTPS certificate.");
    if (result == CURLE_OPERATION_TIMEDOUT) throw std::runtime_error("The repository did not respond in time.");
    if (result != CURLE_OK) throw std::runtime_error("The host could not read the repository over HTTPS.");
    long status = 0;
    curl_easy_getinfo(handle.get(),CURLINFO_RESPONSE_CODE,&status);
    if (status >= 300 && status < 400) throw std::invalid_argument("Enter the final HTTPS index address. Redirects are not followed.");
    if (status != 200) throw std::runtime_error("The repository returned HTTP " + std::to_string(status) + ".");
    return std::move(out.bytes);
  }
}  // namespace library_catalog::community
