// HTTPS on Windows (http_tls.h): WinHTTP, which checks the certificate against the system's store and follows redirects.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

#include "http_tls.h"

namespace rexglue_guide::http {

namespace {

std::wstring Wide(const std::string& s) {
  return std::wstring(s.begin(), s.end());  // hosts, methods, paths and headers are ASCII
}

}  // namespace

Response RequestTls(const Call& call, [[maybe_unused]] std::string* location) {
  static const HINTERNET session = WinHttpOpen(Wide(kUserAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  Response response;
  if (!session) {
    response.error = kNoConnection;
    return response;
  }
  const HINTERNET connection = WinHttpConnect(session, Wide(call.endpoint.host).c_str(), call.endpoint.port, 0);
  const HINTERNET request = connection ? WinHttpOpenRequest(connection, Wide(call.method).c_str(), Wide(call.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
  const auto finish = [&](const char* error) {
    if (error) response.error = error;
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    return response;
  };
  if (!request) return finish(kNoServer);
  WinHttpSetTimeouts(request, call.timeout_ms, call.timeout_ms, call.timeout_ms, call.timeout_ms);

  std::string headers;
  if (!call.token.empty()) headers += "Authorization: Bearer " + call.token + "\r\n";
  if (call.HasBody()) headers += "Content-Type: " + call.content_type + "\r\n";
  const std::wstring wide_headers = Wide(headers);
  const DWORD body_size = DWORD(call.body.size());
  const bool sent = WinHttpSendRequest(request, wide_headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wide_headers.c_str(), DWORD(wide_headers.size()), const_cast<char*>(call.body.data()), body_size, body_size, 0);
  if (!sent || !WinHttpReceiveResponse(request, nullptr)) return finish(GetLastError() == ERROR_WINHTTP_SECURE_FAILURE ? kBadCertificate : kNoAnswer);

  DWORD status = 0, size = sizeof(status);
  WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
  char buffer[16384];
  for (DWORD n = 0; WinHttpReadData(request, buffer, sizeof(buffer), &n) && n; n = 0) response.body.append(buffer, n);
  response.status = int(status);
  return finish(nullptr);
}

}  // namespace rexglue_guide::http
