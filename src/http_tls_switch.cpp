// HTTPS on the Switch (http_tls.h): the console's TLS service (ssl) over a connected socket, with HTTP/1.1 as text over
// that. The service checks the certificate against the console's own trusted ones. Let's Encrypt's root, which signed the
// RexLiveless server's, is among them since system version 10.1.0.

#include <cerrno>
#include <unistd.h>

#include <switch.h>

#include "http_tls.h"
#include "log.h"

namespace rexglue_guide::http {

namespace {

constexpr u32 kSslSessions = 3;

// One for the program's life; null when the console gives none.
SslContext* Context() {
  static SslContext context;
  static const bool made = [] {
    Result result = sslInitialize(kSslSessions);
    if (R_SUCCEEDED(result)) result = sslCreateContext(&context, SslVersion_TlsV12);
    if (R_FAILED(result)) RG_WARN("RexLiveless: the console's TLS service could not be used (0x{:X})", result);
    return R_SUCCEEDED(result);
  }();
  return made ? &context : nullptr;
}

// A TLS connection over a socket, both closed with it.
class Stream {
 public:
  Stream(SslContext* context, int socket) : socket_(socket), made_(R_SUCCEEDED(sslContextCreateConnection(context, &connection_))) {}
  ~Stream() {
    if (made_) sslConnectionClose(&connection_);
    if (socket_ >= 0) close(socket_);
  }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;

  // The socket stays ours to close, and the library says so by answering that it has none to give back (ENOENT).
  bool Start(const std::string& host) {
    if (!made_ || R_FAILED(sslConnectionSetOption(&connection_, SslOptionType_DoNotCloseSocket, true))) return false;
    errno = 0;
    if (socketSslConnectionSetSocketDescriptor(&connection_, socket_) < 0 && errno != ENOENT) return false;
    if (R_FAILED(sslConnectionSetHostName(&connection_, host.c_str(), u32(host.size() + 1)))) return false;
    if (R_FAILED(sslConnectionSetVerifyOption(&connection_, SslVerifyOption_PeerCa | SslVerifyOption_HostName | SslVerifyOption_DateCheck))) return false;
    return R_SUCCEEDED(sslConnectionSetIoMode(&connection_, SslIoMode_Blocking));
  }

  bool Handshake() {
    u32 certificate_bytes = 0, certificates = 0;
    const Result result = sslConnectionDoHandshake(&connection_, &certificate_bytes, &certificates, nullptr, 0);
    if (R_SUCCEEDED(result)) return true;
    is_certificate_bad_ = R_FAILED(sslConnectionGetVerifyCertError(&connection_));
    RG_WARN("RexLiveless: no TLS connection to the server (0x{:X})", result);
    return false;
  }
  bool IsCertificateBad() const { return is_certificate_bad_; }

  bool Send(const std::string& text) {
    for (size_t sent = 0; sent < text.size();) {
      u32 written = 0;
      if (R_FAILED(sslConnectionWrite(&connection_, text.data() + sent, u32(text.size() - sent), &written)) || written == 0) return false;
      sent += written;
    }
    return true;
  }

  // All there is until the server closes, which the request asks it to.
  std::string ReceiveAll() {
    std::string text;
    char buffer[16384];
    for (u32 read = 0; R_SUCCEEDED(sslConnectionRead(&connection_, buffer, sizeof(buffer), &read)) && read != 0; read = 0) text.append(buffer, read);
    return text;
  }

 private:
  SslConnection connection_{};
  int socket_;
  bool made_;
  bool is_certificate_bad_ = false;
};

}  // namespace

Response RequestTls(const Call& call, std::string* location) {
  Response response;
  SslContext* const context = Context();
  if (!context) {
    response.error = kNoConnection;
    return response;
  }
  const int socket = Connect(call.endpoint, call.timeout_ms, &response.error);
  if (socket < 0) return response;
  Stream stream(context, socket);
  if (!stream.Start(call.endpoint.host)) {
    response.error = kNoConnection;
  } else if (!stream.Handshake()) {
    response.error = stream.IsCertificateBad() ? kBadCertificate : kNoAnswer;
  } else if (!stream.Send(RequestText(call))) {
    response.error = kDropped;
  } else {
    response = ParseResponse(stream.ReceiveAll(), location);
  }
  return response;
}

}  // namespace rexglue_guide::http
