#include "discord_listener.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <vector>

#include "net_internal.h"
#include "sockets.h"

namespace rexglue_guide {

namespace {

// Browsers open connections they don't use, so several are kept, the newest.
constexpr size_t kMostConnections = 8;
constexpr size_t kMostRequest = 16 * 1024;

// The code in a request for /discord, empty when it has none; nullopt for a request for anything else (a browser asks for
// an icon too).
std::optional<std::string> CodeIn(std::string_view request) {
  constexpr std::string_view kStart = "GET /discord";
  if (!request.starts_with(kStart)) return std::nullopt;
  request.remove_prefix(kStart.size());
  if (request.starts_with(' ')) return "";
  constexpr std::string_view kCode = "?code=";
  if (!request.starts_with(kCode)) return std::nullopt;
  request.remove_prefix(kCode.size());
  const std::string_view code = request.substr(0, request.find(' '));
  const auto allowed = [](unsigned char c) { return std::isalnum(c) != 0; };
  if (code.empty() || code.size() > 32 || !std::all_of(code.begin(), code.end(), allowed)) return std::nullopt;
  return std::string(code);
}

std::string Answer(const std::optional<std::string>& code) {
  std::string body = "Nothing here.";
  if (code) {
    const std::string title = code->empty() ? "That didn't work" : "Done here";
    const std::string text = code->empty() ? "The game says why. You can close this page and go back to it." : "You can close this page and go back to the game.";
    body = "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>" + title + ", RexLiveless</title>"
           "<style>body{margin:0;min-height:100vh;display:grid;place-items:center;background:#1b2028;color:#eef1f5;font:16px/1.5 \"Segoe UI\",system-ui,sans-serif}"
           "main{max-width:460px;margin:24px;padding:28px;background:#262d37;border:1px solid #3b4452;border-radius:10px}h1{font-size:22px;font-weight:600;margin:0 0 12px}p{margin:0}</style>"
           "</head><body><main><h1>" + title + "</h1><p>" + text + "</p></main></body></html>";
  }
  return std::string(code ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found") +
         "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " + std::to_string(body.size()) +
         "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'\r\nConnection: close\r\n\r\n" + body;
}

}  // namespace

struct DiscordListener::Sockets {
  struct Connection {
    native_t socket;
    std::string request;
  };
  native_t listening = kBadNative;
  uint16_t port = 0;
  std::vector<Connection> connections;  // oldest first
};

DiscordListener::DiscordListener() : sockets_(std::make_unique<Sockets>()) {
  EnsureSockets();
  const native_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == kBadNative) return;
  sockets_->listening = s;
#if defined(_WIN32)
  // Without it, another program could take the port over.
  const int exclusive = 1;
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#endif
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  if (bind(s, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(s, int(kMostConnections)) != 0) return;
  if (getsockname(s, reinterpret_cast<sockaddr*>(&address), &length) != 0) return;
  net::SetNonBlocking(s, true);
  sockets_->port = ntohs(address.sin_port);
}

DiscordListener::~DiscordListener() {
  for (const Sockets::Connection& connection : sockets_->connections) net::CloseNative(connection.socket);
  if (sockets_->listening != kBadNative) net::CloseNative(sockets_->listening);
}

uint16_t DiscordListener::port() const {
  return sockets_->port;
}

std::optional<std::string> DiscordListener::Poll() {
  if (!port()) return std::nullopt;
  std::vector<Sockets::Connection>& connections = sockets_->connections;
  for (;;) {
    const native_t s = accept(sockets_->listening, nullptr, nullptr);
    if (s == kBadNative) break;
    net::SetNonBlocking(s, true);
    if (connections.size() == kMostConnections) {
      net::CloseNative(connections.front().socket);
      connections.erase(connections.begin());
    }
    connections.push_back({s, ""});
  }

  std::optional<std::string> brought;
  std::erase_if(connections, [&brought](Sockets::Connection& connection) {
    char buffer[4096];
    const int n = int(recv(connection.socket, buffer, int(sizeof(buffer)), 0));
    if (n < 0 && net::NativeError() == net::kWsaEWouldBlock) return false;
    if (n > 0) connection.request.append(buffer, size_t(n));
    const bool whole = connection.request.find("\r\n\r\n") != std::string::npos;
    if (n > 0 && !whole && connection.request.size() < kMostRequest) return false;
    if (whole) {
      const std::optional<std::string> code = CodeIn(connection.request);
      // Small enough for a new connection to take at once.
      const std::string answer = Answer(code);
      send(connection.socket, answer.data(), int(answer.size()), kSendFlags);
      if (code) brought = code;
    }
    net::CloseNative(connection.socket);
    return true;
  });
  return brought;
}

}  // namespace rexglue_guide
