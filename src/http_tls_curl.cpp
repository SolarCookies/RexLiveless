// HTTPS on Linux (http_tls.h): the system's libcurl, loaded while the program runs, so the build needs no curl headers
// or library. The option and error numbers are libcurl's stable ABI (curl.h). It checks the certificate against the
// system's trusted ones and follows redirects.

#include <dlfcn.h>

#include <type_traits>

#include "http_tls.h"

namespace rexglue_guide::http {

namespace {

namespace curl {

using Handle = void;
struct Slist;

constexpr int kOptWriteData = 10001;
constexpr int kOptUrl = 10002;
constexpr int kOptPostFields = 10015;
constexpr int kOptUserAgent = 10018;
constexpr int kOptHttpHeader = 10023;
constexpr int kOptCustomRequest = 10036;
constexpr int kOptPost = 47;
constexpr int kOptFollowLocation = 52;
constexpr int kOptMaxRedirs = 68;
constexpr int kOptPostFieldSize = 60;
constexpr int kOptNoSignal = 99;
constexpr int kOptTimeoutMs = 155;
constexpr int kOptConnectTimeoutMs = 156;
constexpr int kOptWriteFunction = 20011;
constexpr int kInfoResponseCode = 0x200002;
constexpr long kGlobalDefault = 3;
constexpr int kErrorCouldntResolveHost = 6;
constexpr int kErrorSslConnect = 35;
constexpr int kErrorPeerFailedVerification = 60;
constexpr int kErrorSslCaCert = 77;

struct Api {
  int (*global_init)(long flags);
  Handle* (*easy_init)();
  int (*easy_setopt)(Handle* easy, int option, ...);
  int (*easy_perform)(Handle* easy);
  int (*easy_getinfo)(Handle* easy, int info, ...);
  void (*easy_cleanup)(Handle* easy);
  Slist* (*slist_append)(Slist* list, const char* text);
  void (*slist_free_all)(Slist* list);
};

// The first libcurl there is (Debian and Ubuntu desktops often have only the
// GnuTLS build), or nullptr.
const Api* Load() {
  static const Api* const api = []() -> const Api* {
    static Api loaded;
    for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"}) {
      void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
      if (!lib) continue;
      const auto get = [lib](auto& fn, const char* symbol) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, symbol));
        return fn != nullptr;
      };
      if (get(loaded.global_init, "curl_global_init") && get(loaded.easy_init, "curl_easy_init") &&
          get(loaded.easy_setopt, "curl_easy_setopt") && get(loaded.easy_perform, "curl_easy_perform") &&
          get(loaded.easy_getinfo, "curl_easy_getinfo") && get(loaded.easy_cleanup, "curl_easy_cleanup") &&
          get(loaded.slist_append, "curl_slist_append") && get(loaded.slist_free_all, "curl_slist_free_all") &&
          loaded.global_init(kGlobalDefault) == 0) {
        return &loaded;
      }
      dlclose(lib);
    }
    return nullptr;
  }();
  return api;
}

size_t Append(char* data, size_t size, size_t count, void* out) {
  static_cast<std::string*>(out)->append(data, size * count);
  return size * count;
}

}  // namespace curl

}  // namespace

Response RequestTls(const Call& call, [[maybe_unused]] std::string* location) {
  Response response;
  const curl::Api* api = curl::Load();
  if (!api) {
    response.error = "HTTPS needs libcurl: install your distribution's libcurl package.";
    return response;
  }
  curl::Handle* easy = api->easy_init();
  if (!easy) {
    response.error = kNoConnection;
    return response;
  }
  const std::string url = "https://" + call.endpoint.host + ":" + std::to_string(call.endpoint.port) + call.path;
  curl::Slist* headers = nullptr;
  if (!call.token.empty()) headers = api->slist_append(headers, ("Authorization: Bearer " + call.token).c_str());
  if (call.HasBody()) headers = api->slist_append(headers, ("Content-Type: " + call.content_type).c_str());
  headers = api->slist_append(headers, "Expect:");  // no 100-continue round trip
  api->easy_setopt(easy, curl::kOptUrl, url.c_str());
  api->easy_setopt(easy, curl::kOptUserAgent, kUserAgent);
  api->easy_setopt(easy, curl::kOptHttpHeader, headers);
  api->easy_setopt(easy, curl::kOptNoSignal, 1L);  // runs on the worker thread
  api->easy_setopt(easy, curl::kOptConnectTimeoutMs, long(call.timeout_ms));
  api->easy_setopt(easy, curl::kOptTimeoutMs, long(call.timeout_ms));
  // curl leaves the token off for another host.
  api->easy_setopt(easy, curl::kOptFollowLocation, 1L);
  api->easy_setopt(easy, curl::kOptMaxRedirs, 3L);
  api->easy_setopt(easy, curl::kOptWriteFunction, &curl::Append);
  api->easy_setopt(easy, curl::kOptWriteData, &response.body);
  if (call.method == "POST") {
    api->easy_setopt(easy, curl::kOptPost, 1L);
  } else if (call.method != "GET") {
    api->easy_setopt(easy, curl::kOptCustomRequest, call.method.c_str());
  }
  if (call.HasBody()) {
    api->easy_setopt(easy, curl::kOptPostFields, call.body.data());
    api->easy_setopt(easy, curl::kOptPostFieldSize, long(call.body.size()));
  }
  const int code = api->easy_perform(easy);
  if (code == 0) {
    long status = 0;
    api->easy_getinfo(easy, curl::kInfoResponseCode, &status);
    response.status = int(status);
  } else {
    const bool bad_certificate = code == curl::kErrorSslConnect || code == curl::kErrorPeerFailedVerification || code == curl::kErrorSslCaCert;
    response.body.clear();
    response.error = code == curl::kErrorCouldntResolveHost ? kNoServer : bad_certificate ? kBadCertificate : kNoAnswer;
  }
  api->slist_free_all(headers);
  api->easy_cleanup(easy);
  return response;
}

}  // namespace rexglue_guide::http
