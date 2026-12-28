#pragma once
// HTTPS for the HTTP client (http.cpp), by what each system has of its own, so that no build brings a TLS library or a
// list of trusted certificates along. CMakeLists.txt compiles the one file that fits:
//
//   http_tls_windows.cpp  WinHTTP
//   http_tls_curl.cpp     Linux: the system's libcurl, loaded while the program runs
//   http_tls_apple.mm     Mac, iPad and iPhone: NSURLSession
//   http_tls_android.cpp  the app's own Java, through HttpsURLConnection
//   http_tls_switch.cpp   the console's TLS service, over a socket of ours

#include <string>

#include "http.h"

namespace rexglue_guide::http {

// One request as it goes out.
struct Call {
  Endpoint endpoint;
  std::string method;
  std::string path;
  std::string body;
  std::string token;  // the sign in, empty for none
  std::string content_type;
  int timeout_ms = 0;

  bool HasBody() const { return !body.empty() || method == "POST" || method == "PUT"; }
};

inline constexpr const char* kUserAgent = "RexglueGuide/1.0";

// What a request that got no answer says, on every system.
inline constexpr const char* kNoConnection = "Can't open a network connection.";
inline constexpr const char* kNoServer = "Can't find the RexLiveless server.";
inline constexpr const char* kNoAnswer = "Can't connect to the RexLiveless server.";
inline constexpr const char* kBadCertificate = "The RexLiveless server's certificate isn't valid.";
inline constexpr const char* kDropped = "The connection to the RexLiveless server dropped.";

// The request over HTTPS, the certificate checked against the system's trusted ones and the host's name. Waits for the
// answer; any thread. *location: where a redirect sends it, left alone by the systems that follow it themselves.
Response RequestTls(const Call& call, std::string* location);

// For a system whose TLS is only a stream (the Switch): the connection, and HTTP/1.1 as text, as plain HTTP has them.
// The socket connected to the endpoint, or -1 with *error set.
int Connect(const Endpoint& endpoint, int timeout_ms, std::string* error);
std::string RequestText(const Call& call);
Response ParseResponse(const std::string& raw, std::string* location);

}  // namespace rexglue_guide::http
