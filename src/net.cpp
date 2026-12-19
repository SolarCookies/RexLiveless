// Sockets and XNet for titles, in place of the rexglue runtime's: the core
// both ways in share (net_internal.h). The rexglue runtime's imports are in
// net_xam.cpp, a native host's calls in native_net.cpp.
//
// Sockets are native sockets in a table of our own. XNet addressing works the
// way a console's does as far as the title can tell: XNetXnAddrToInAddr hands
// out an opaque IN_ADDR per peer, and datagrams from that peer arrive from the
// same IN_ADDR. That needs the sender's XNADDR, so every datagram a title
// sends to a peer or broadcasts carries a small header with it.
//
// Several copies of a game on one PC each take a port offset slot, and
// broadcasts go to every slot, so System Link works between them too.

#include "net_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "live.h"
#include "log.h"

namespace rexglue_guide::net {

// ------------------------------------------------------------- platform --

thread_local uint32_t t_last_error = 0;

void EnsureWinsock() {
#if defined(_WIN32)
  static const bool started = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  (void)started;
#endif
}

uint32_t NativeError() {
#if defined(_WIN32)
  return uint32_t(WSAGetLastError());
#else
  switch (errno) {
    case EWOULDBLOCK: return kWsaEWouldBlock;
    case EINPROGRESS: return kWsaEInProgress;
    case EMSGSIZE: return kWsaEMsgSize;
    case EADDRINUSE: return kWsaEAddrInUse;
    case ENOTCONN: return kWsaENotConn;
    case ECONNREFUSED: return 10061;
    case ECONNRESET: return 10054;
    case EPIPE: return 10054;
    case ETIMEDOUT: return 10060;
    case EISCONN: return 10056;
    case EALREADY: return 10037;
    default: return 10004;
  }
#endif
}

void CloseNative(native_t s) {
#if defined(_WIN32)
  closesocket(s);
#else
  close(s);
#endif
}

void SetNonBlocking(native_t s, bool on) {
#if defined(_WIN32)
  u_long v = on ? 1 : 0;
  ioctlsocket(s, FIONBIO, &v);
#else
  const int flags = fcntl(s, F_GETFL, 0);
  fcntl(s, F_SETFL, on ? flags | O_NONBLOCK : flags & ~O_NONBLOCK);
#endif
}

bool Readable(native_t s, int timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(s, &set);
  timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  return select(int(s) + 1, &set, nullptr, nullptr, &tv) > 0;
}

// ------------------------------------------------------------- identity --

namespace {

// The address other machines on the LAN reach us at: the interface that
// routes to the internet (connecting a UDP socket sends nothing).
uint32_t LanAddress() {
  static uint32_t cached = [] {
    EnsureWinsock();
    uint32_t result = 0;
    native_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBadNative) return result;
    sockaddr_in probe{};
    probe.sin_family = AF_INET;
    probe.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &probe.sin_addr);
    if (connect(s, reinterpret_cast<sockaddr*>(&probe), sizeof(probe)) == 0) {
      sockaddr_in local{};
      socklen_t len = sizeof(local);
      if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) result = local.sin_addr.s_addr;
    }
    CloseNative(s);
    return result;
  }();
  return cached;
}

struct Interfaces {
  std::vector<uint32_t> addresses;   // network order
  std::vector<uint32_t> masks;       // each address's subnet mask, network order
  std::vector<uint32_t> broadcasts;  // directed broadcast per subnet
};

// This PC's adapters, refreshed at most every ten seconds: a copy, since another thread may refresh them.
Interfaces LocalInterfaces() {
  static std::mutex mutex;
  static Interfaces cached;
  static auto at = std::chrono::steady_clock::time_point{};
  std::lock_guard lock(mutex);
  if (!cached.addresses.empty() && std::chrono::steady_clock::now() - at < std::chrono::seconds(10)) return cached;
  at = std::chrono::steady_clock::now();
  cached = {};
  auto add = [](uint32_t ip, uint32_t prefix) {
    cached.addresses.push_back(ip);
    cached.masks.push_back(prefix > 0 && prefix <= 32 ? htonl(prefix == 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> prefix)) : 0);
    if (prefix > 0 && prefix < 31) cached.broadcasts.push_back(htonl(ntohl(ip) | ~(0xFFFFFFFFu << (32 - prefix))));
  };
#if defined(_WIN32)
  ULONG size = 15000;
  std::vector<uint8_t> buffer(size);
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
  if (ret == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    ret = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
  }
  if (ret == NO_ERROR) {
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
      if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
      for (auto* ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
        auto* sa = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
        if (sa && sa->sin_family == AF_INET && sa->sin_addr.s_addr) add(sa->sin_addr.s_addr, ua->OnLinkPrefixLength);
      }
    }
  }
#else
  ifaddrs* addrs = nullptr;
  if (getifaddrs(&addrs) == 0) {
    for (ifaddrs* it = addrs; it; it = it->ifa_next) {
      if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
      if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
      uint32_t prefix = 0;
      if (it->ifa_netmask) {
        prefix = uint32_t(__builtin_popcount(ntohl(reinterpret_cast<sockaddr_in*>(it->ifa_netmask)->sin_addr.s_addr)));
      }
      add(reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr.s_addr, prefix);
    }
    freeifaddrs(addrs);
  }
#endif
  std::sort(cached.broadcasts.begin(), cached.broadcasts.end());
  cached.broadcasts.erase(std::unique(cached.broadcasts.begin(), cached.broadcasts.end()), cached.broadcasts.end());
  return cached;
}

// Whether an address is on a network one of this PC's adapters is on (a router's LAN, a VPN's virtual LAN), so it is
// reached directly.
bool OnLocalSubnet(uint32_t ip) {
  if (!ip) return false;
  const Interfaces local = LocalInterfaces();
  for (size_t i = 0; i < local.addresses.size(); ++i) {
    const uint32_t mask = local.masks[i];
    if (mask && (ip & mask) == (local.addresses[i] & mask)) return true;
  }
  return false;
}

bool IsLocalAddress(uint32_t ip) {
  if ((ntohl(ip) >> 24) == 127 || ip == LanAddress()) return true;
  const std::vector<uint32_t> local = LocalInterfaces().addresses;
  return std::find(local.begin(), local.end(), ip) != local.end();
}

// Title ports are the System Link pair 1000/1001; the slot stride leaves room
// for titles that use a few ports around them. 32 slots, so a PC running many
// copies at once (tests, or several players on one machine) still gives each
// its own pair; a search's broadcast goes to every slot's port.
constexpr uint16_t kBasePort = 1001;
constexpr uint16_t kSlotStride = 10;
constexpr uint16_t kSlotCount = 32;

std::mutex g_offset_mutex;
bool g_offset_resolved = false;
bool g_slots_full = false;  // every slot was taken when this copy chose one
uint16_t g_offset = 0;
std::unordered_map<uint16_t, native_t> g_reservations;

native_t ReservePort(uint16_t port) {
  native_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == kBadNative) return s;
#if defined(_WIN32)
  const BOOL exclusive = TRUE;
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    CloseNative(s);
    return kBadNative;
  }
  return s;
}

}  // namespace

void ReleaseReservation(uint16_t port) {
  std::lock_guard lock(g_offset_mutex);
  auto it = g_reservations.find(port);
  if (it == g_reservations.end()) return;
  CloseNative(it->second);
  g_reservations.erase(it);
}

void KeepReservation(uint16_t title_port, uint16_t port) {
  if (title_port != kBasePort - 1 && title_port != kBasePort) return;  // only the slot's own pair is reserved
  std::lock_guard lock(g_offset_mutex);
  if (g_reservations.count(port)) return;
  const native_t s = ReservePort(port);
  if (s == kBadNative) {
    RG_WARN("Rexglue Guide: System Link port {} could not be kept for this copy after its socket closed", port);
    return;
  }
  g_reservations[port] = s;
}

namespace {

uint64_t MachineHash() {
  static const uint64_t hash = [] {
    char host[256] = {};
#if defined(_WIN32)
    DWORD len = sizeof(host);
    GetComputerNameA(host, &len);
#else
    gethostname(host, sizeof(host));
#endif
    return std::hash<std::string>{}(host) * 0x9E3779B97F4A7C15ULL;
  }();
  return hash;
}

}  // namespace

// --------------------------------------------------------------- tokens --

// IN_ADDRs handed to titles for XNet peers: 0xAB0000nn, one per instance.
// A peer as the title addresses it: an instance and a session key (XNKID), as
// a console's secure association was. A title may hold several at once to one
// instance (Nuts & Bolts: its lobby's session and its match's), each with
// traffic of its own, so each pair gets its own IN_ADDR (Kid and Peer are in
// net_internal.h).

namespace {

// The outside port a peer's title socket was heard from, or 0.
uint16_t ObservedPortFor(const Peer& peer, uint16_t title_port) {
  for (const ObservedPort& o : peer.observed_ports) {
    if (o.title_port && o.title_port == title_port) return o.port;
  }
  return 0;
}

std::mutex g_peers_mutex;
std::unordered_map<uint32_t, Peer> g_peers;
uint32_t g_next_token = 0xAB000001;

}  // namespace

Kid ReadKid(const uint8_t* p) {
  Kid kid{};
  if (p) std::memcpy(kid.data(), p, kid.size());
  return kid;
}

uint32_t TokenFor(const XnAddr& addr, const Kid& kid) {
  std::lock_guard lock(g_peers_mutex);
  uint32_t observed_ip = 0;
  std::array<ObservedPort, 4> observed_ports{};
  for (auto& [token, peer] : g_peers) {
    if (!peer.addr.SameMachine(addr)) continue;
    if (peer.kid == kid) {
      peer.addr = addr;
      return token;
    }
    if (peer.observed_ip) {
      observed_ip = peer.observed_ip;
      observed_ports = peer.observed_ports;
    }
  }
  const uint32_t token = g_next_token++;
  g_peers[token] = {addr, kid, observed_ip, observed_ports};
  return token;
}

namespace {

// The IN_ADDR a datagram is delivered from. One sent without a session key (a
// broadcast, or a peer on the older header) comes from the instance's IN_ADDR
// as before: its keyless one, else the one the title got first. One with a key
// comes from the IN_ADDR for that pair, handed out now if new (a peer joining
// a session of ours).
uint32_t TokenForReceived(const XnAddr& addr, const Kid& kid) {
  if (kid == Kid{}) {
    std::lock_guard lock(g_peers_mutex);
    uint32_t found = 0;
    for (auto& [token, peer] : g_peers) {
      if (!peer.addr.SameMachine(addr)) continue;
      if (peer.kid == kid) {
        found = token;
        break;
      }
      if (!found || token < found) found = token;
    }
    if (found) {
      g_peers[found].addr = addr;
      return found;
    }
  }
  return TokenFor(addr, kid);
}

}  // namespace

bool LookupToken(uint32_t token, Peer* out) {
  std::lock_guard lock(g_peers_mutex);
  auto it = g_peers.find(token);
  if (it == g_peers.end()) return false;
  *out = it->second;
  return true;
}

namespace {

// Where an instance's datagrams come from holds for all its sessions. A router
// may give each title socket a port of its own outside, and only that port
// reaches the socket back, so it is kept per title port (when the sender's
// header names it).
void NoteObserved(uint32_t token, uint32_t ip, uint16_t title_port, uint16_t port) {
  std::lock_guard lock(g_peers_mutex);
  auto it = g_peers.find(token);
  if (it == g_peers.end()) return;
  const XnAddr addr = it->second.addr;
  for (auto& [t, peer] : g_peers) {
    if (!peer.addr.SameMachine(addr)) continue;
    peer.observed_ip = ip;
    if (!title_port) continue;
    ObservedPort* slot = nullptr;
    for (ObservedPort& o : peer.observed_ports) {
      if (o.title_port == title_port) {
        slot = &o;
        break;
      }
      if (!slot && !o.title_port) slot = &o;
    }
    if (!slot) slot = &peer.observed_ports[0];
    if (slot->title_port != title_port || slot->port != port) {
      const uint32_t host = ntohl(ip);
      RG_INFO("RexLiveless: peer heard directly from {}.{}.{}.{}:{} (its title port {})", host >> 24, (host >> 16) & 255,
                  (host >> 8) & 255, host & 255, port, title_port);
    }
    *slot = {title_port, port};
  }
}

// ---------------------------------------------------------------- header --

// magic, sequence, the sender's XNADDR, the session key it sent for (zero for
// broadcasts), the title port it sent from: the receiver delivers it from its
// IN_ADDR for that pair and that port, whatever port a router rewrote it to.
// Older headers (RXS2, 52 bytes, no port; RXSL, 44 bytes, no key either) are
// still read.
constexpr uint8_t kMagic[4] = {'R', 'X', 'S', '3'};
constexpr size_t kHeaderSize = 54;
constexpr uint8_t kMagicV2[4] = {'R', 'X', 'S', '2'};
constexpr size_t kHeaderSizeV2 = 52;
constexpr uint8_t kMagicV1[4] = {'R', 'X', 'S', 'L'};
constexpr size_t kHeaderSizeV1 = 44;
std::atomic<uint32_t> g_sequence{std::random_device{}()};

void WriteHeader(uint8_t* out, uint32_t sequence, const Kid& kid, uint16_t title_port) {
  std::memcpy(out, kMagic, 4);
  out[4] = uint8_t(sequence >> 24);
  out[5] = uint8_t(sequence >> 16);
  out[6] = uint8_t(sequence >> 8);
  out[7] = uint8_t(sequence);
  LocalXnAddr().Write(out + 8);
  std::memcpy(out + 44, kid.data(), kid.size());
  out[52] = uint8_t(title_port >> 8);
  out[53] = uint8_t(title_port);
}

// The header's size, or 0 when the datagram has none. title_port is 0 when the
// header doesn't say.
size_t ParseHeader(const uint8_t* buf, size_t len, XnAddr* sender, Kid* kid, uint32_t* sequence, uint16_t* title_port) {
  size_t size;
  *title_port = 0;
  if (len >= kHeaderSize && std::memcmp(buf, kMagic, 4) == 0) {
    size = kHeaderSize;
    *kid = ReadKid(buf + 44);
    *title_port = uint16_t((buf[52] << 8) | buf[53]);
  } else if (len >= kHeaderSizeV2 && std::memcmp(buf, kMagicV2, 4) == 0) {
    size = kHeaderSizeV2;
    *kid = ReadKid(buf + 44);
  } else if (len >= kHeaderSizeV1 && std::memcmp(buf, kMagicV1, 4) == 0) {
    size = kHeaderSizeV1;
    *kid = Kid{};
  } else {
    return 0;
  }
  *sequence = (uint32_t(buf[4]) << 24) | (uint32_t(buf[5]) << 16) | (uint32_t(buf[6]) << 8) | buf[7];
  sender->Read(buf + 8);
  return size;
}

// Fanned-out broadcasts reach a peer several times; deliver each once.
bool IsDuplicate(uint32_t token, uint32_t sequence) {
  static std::mutex mutex;
  static std::unordered_map<uint32_t, std::deque<uint32_t>> recent;
  std::lock_guard lock(mutex);
  auto& seen = recent[token];
  if (std::find(seen.begin(), seen.end(), sequence) != seen.end()) return true;
  seen.push_back(sequence);
  if (seen.size() > 64) seen.pop_front();
  return false;
}

}  // namespace

// --------------------------------------------------------------- sockets --

std::mutex g_socks_mutex;
std::unordered_map<uint32_t, std::shared_ptr<Sock>> g_socks;

std::shared_ptr<Sock> FindSock(uint32_t handle) {
  std::lock_guard lock(g_socks_mutex);
  auto it = g_socks.find(handle);
  return it == g_socks.end() ? nullptr : it->second;
}

sockaddr_in Native(uint32_t ip_net, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = ip_net;
  a.sin_port = htons(port);
  return a;
}

namespace {

int SendNative(native_t fd, const void* data, size_t size, const sockaddr_in& to) {
  return int(sendto(fd, static_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to)));
}

// ---------------------------------------------------------------- relay --

// Players on different networks often can't reach each other directly, so
// datagrams for a peer behind another public address also go through the
// RexLiveless relay until the peer is heard from directly. Every title UDP
// socket registers with the relay every few seconds, which also keeps its NAT
// mapping open. Copies arriving both ways are dropped as duplicates.
//   RXRG xuid key(16) port   registration (port: the title's, before offset)
//   RXRL xuid port from packet   a datagram for that account's socket for
//                                title port `port`, sent from title port `from`

constexpr size_t kRelayHeaderSize = 16;

struct Relay {
  bool ok = false;
  sockaddr_in addr{};
  uint8_t key[16] = {};
  uint64_t xuid = 0;
  uint32_t public_ip = 0;
};

Relay CurrentRelay() {
  static std::mutex mutex;
  static Relay cached;
  static std::string host;
  static auto at = std::chrono::steady_clock::time_point{};
  std::lock_guard lock(mutex);
  if (std::chrono::steady_clock::now() - at < std::chrono::seconds(1)) return cached;
  at = std::chrono::steady_clock::now();
  const auto live = live::Snapshot();
  Relay r;
  if (live.signed_in && live.relay_port && live.relay_key.size() == 32 && !live.server_host.empty()) {
    if (host != live.server_host || !cached.ok) {
      addrinfo hints{}, *found = nullptr;
      hints.ai_family = AF_INET;
      hints.ai_socktype = SOCK_DGRAM;
      if (getaddrinfo(live.server_host.c_str(), nullptr, &hints, &found) == 0 && found) {
        r.addr = *reinterpret_cast<sockaddr_in*>(found->ai_addr);
        r.ok = true;
        freeaddrinfo(found);
      }
    } else {
      r.addr = cached.addr;
      r.ok = true;
    }
    host = live.server_host;
    r.addr.sin_port = htons(live.relay_port);
    for (int i = 0; i < 16; ++i) r.key[i] = uint8_t(std::stoi(live.relay_key.substr(size_t(i) * 2, 2), nullptr, 16));
    r.xuid = live.me.xuid;
    inet_pton(AF_INET, live.public_ip.c_str(), &r.public_ip);
  }
  cached = r;
  return cached;
}

// REXLIVELESS_FORCE_RELAY=1 sends peer traffic only through the relay (for
// testing it between copies on one PC).
bool ForceRelay() {
  static const bool force = [] {
    const char* env = std::getenv("REXLIVELESS_FORCE_RELAY");
    return env && env[0] == '1';
  }();
  return force;
}

// Hearing from a peer directly shows only that its datagrams reach us, not
// that ours reach it (its router may drop them), so a peer on another network
// keeps getting a relayed copy as well; the receiver drops whichever arrives
// second.
bool UseRelay(const Peer& peer, const Relay& relay) {
  if (!relay.ok || !peer.addr.Xuid()) return false;
  if (ForceRelay()) return true;
  // Another network: a public address that isn't ours, and not this PC.
  return peer.addr.ina_online && relay.public_ip && peer.addr.ina_online != relay.public_ip &&
         !IsLocalAddress(peer.addr.ina);
}

void PutXuid(uint8_t* out, uint64_t xuid) {
  for (int i = 0; i < 8; ++i) out[i] = uint8_t(xuid >> (56 - 8 * i));
}

void RegisterWithRelay(native_t fd, uint16_t title_port, const Relay& relay) {
  uint8_t msg[30];
  std::memcpy(msg, "RXRG", 4);
  PutXuid(msg + 4, relay.xuid);
  std::memcpy(msg + 12, relay.key, 16);
  msg[28] = uint8_t(title_port >> 8);
  msg[29] = uint8_t(title_port);
  SendNative(fd, msg, sizeof(msg), relay.addr);
}

// Keeps every bound title UDP socket registered (and its NAT mapping open).
void RelayThread() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(5));
    const Relay relay = CurrentRelay();
    if (!relay.ok) continue;
    std::vector<std::shared_ptr<Sock>> socks;
    {
      std::lock_guard lock(g_socks_mutex);
      for (auto& [handle, s] : g_socks) {
        if (s->type != 1 && s->title_port) socks.push_back(s);
      }
    }
    for (auto& s : socks) RegisterWithRelay(s->fd, s->title_port, relay);
  }
}

void StartRelayRegistration(const Sock& s) {
  static std::once_flag started;
  std::call_once(started, [] { std::thread(RelayThread).detach(); });
  const Relay relay = CurrentRelay();
  if (relay.ok) RegisterWithRelay(s.fd, s.title_port, relay);
}

void SendViaRelay(native_t fd, const Relay& relay, uint64_t xuid, uint16_t title_port, uint16_t from_port,
                  const uint8_t* packet, size_t size) {
  std::vector<uint8_t> msg(kRelayHeaderSize + size);
  std::memcpy(msg.data(), "RXRL", 4);
  PutXuid(msg.data() + 4, xuid);
  msg[12] = uint8_t(title_port >> 8);
  msg[13] = uint8_t(title_port);
  msg[14] = uint8_t(from_port >> 8);
  msg[15] = uint8_t(from_port);
  std::memcpy(msg.data() + kRelayHeaderSize, packet, size);
  SendNative(fd, msg.data(), msg.size(), relay.addr);
}

// The title server takes a connection only if it opens with "RXAU", the
// player's XUID and their relay key (the server's HMAC of that XUID), so nobody
// can collect someone else's crates. Connects within 5 s and sends that before
// any of the title's bytes.
bool ConnectTitleServer(Sock& s, const sockaddr_in& to) {
  const auto live = live::Snapshot();
  if (!live.signed_in || live.relay_key.size() != 32) {
    t_last_error = 10051;  // WSAENETUNREACH
    return false;
  }
  uint8_t hello[28];
  std::memcpy(hello, "RXAU", 4);
  PutXuid(hello + 4, live.me.xuid);
  for (int i = 0; i < 16; ++i) hello[12 + i] = uint8_t(std::stoi(live.relay_key.substr(size_t(i) * 2, 2), nullptr, 16));

  SetNonBlocking(s.fd, true);
  bool connected = connect(s.fd, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0;
  if (!connected) {
    const uint32_t e = NativeError();
    if (e == kWsaEWouldBlock || e == kWsaEInProgress) {
      fd_set write_set, error_set;
      FD_ZERO(&write_set);
      FD_ZERO(&error_set);
      FD_SET(s.fd, &write_set);
      FD_SET(s.fd, &error_set);
      timeval tv{5, 0};
      int value = 0;
      socklen_t size = sizeof(value);
      connected = select(int(s.fd) + 1, nullptr, &write_set, &error_set, &tv) > 0 && FD_ISSET(s.fd, &write_set) &&
                  getsockopt(s.fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&value), &size) == 0 && value == 0;
    }
  }
  connected = connected && send(s.fd, reinterpret_cast<const char*>(hello), int(sizeof(hello)), kSendFlags) == int(sizeof(hello));
  SetNonBlocking(s.fd, s.nonblocking);
  if (!connected) t_last_error = 10061;  // WSAECONNREFUSED
  return connected;
}

}  // namespace

// A datagram for a peer, a broadcast, or a plain address.
int SendDatagram(Sock& s, const uint8_t* data, uint32_t size, const TitleAddr& to) {
  const bool broadcast = to.addr == 0xFFFFFFFFu || (to.addr & 0xFFu) == 0xFFu;
  Peer peer;
  const bool is_peer = !broadcast && LookupToken(to.addr, &peer);
  if (!broadcast && !is_peer) {
    const int sent = SendNative(s.fd, data, size, Native(htonl(to.addr), to.port));
    if (sent < 0) t_last_error = NativeError();
    return sent;
  }

  std::vector<uint8_t> packet(kHeaderSize + size);
  WriteHeader(packet.data(), g_sequence.fetch_add(1), is_peer ? peer.kid : Kid{}, s.title_port);
  std::memcpy(packet.data() + kHeaderSize, data, size);

  if (is_peer) {
    const uint16_t offset = peer.addr.port_online >= kBasePort ? uint16_t(peer.addr.port_online - kBasePort) : 0;
    uint32_t ip = peer.observed_ip ? peer.observed_ip : (peer.addr.ina ? peer.addr.ina : peer.addr.ina_online);
    // Not heard from yet, and its main adapter on no network we share: one of its other adapters that is (a VPN's
    // virtual LAN, a second network).
    if (!peer.observed_ip && !IsLocalAddress(ip) && !OnLocalSubnet(ip)) {
      for (int i = 0; i < XnAddr::kAlternates; ++i) {
        const uint32_t other = peer.addr.Alternate(i);
        if (OnLocalSubnet(other)) {
          ip = other;
          break;
        }
      }
    }
    if (IsLocalAddress(ip) || IsLocalAddress(peer.addr.ina)) ip = htonl(INADDR_LOOPBACK);
    // Same public address means same NAT: use the LAN address instead.
    const auto live = live::Snapshot();
    if (!IsLocalAddress(ip) && peer.addr.ina && peer.addr.ina_online && !peer.observed_ip &&
        peer.addr.ina_online != peer.addr.ina) {
      uint32_t mine = 0;
      inet_pton(AF_INET, live.public_ip.c_str(), &mine);
      ip = peer.addr.ina_online == mine ? peer.addr.ina : peer.addr.ina_online;
    }
    // Back to the port its datagrams came from: a router that rewrote the
    // sender's port lets replies in only there.
    uint16_t port = uint16_t(to.port + offset);
    if (peer.observed_ip && ip == peer.observed_ip) {
      if (const uint16_t observed = ObservedPortFor(peer, to.port)) port = observed;
    }
    const Relay relay = CurrentRelay();
    const bool relayed = UseRelay(peer, relay);
    if (!(relayed && ForceRelay()) &&
        SendNative(s.fd, packet.data(), packet.size(), Native(ip, port)) < 0 && !relayed) {
      t_last_error = NativeError();
      return -1;
    }
    if (relayed) SendViaRelay(s.fd, relay, peer.addr.Xuid(), to.port, s.title_port, packet.data(), packet.size());
    return int(size);
  }

  // Broadcast: each subnet (the limited broadcast leaves through one adapter
  // only), plus loopback, on every slot's copy of the port.
  const int on = 1;
  setsockopt(s.fd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
  std::vector<uint32_t> targets = LocalInterfaces().broadcasts;
  targets.push_back(htonl(INADDR_BROADCAST));
  targets.push_back(htonl(INADDR_LOOPBACK));
  for (uint16_t slot = 0; slot < kSlotCount; ++slot) {
    for (uint32_t ip : targets) SendNative(s.fd, packet.data(), packet.size(), Native(ip, uint16_t(to.port + slot * kSlotStride)));
  }
  return int(size);
}


// One datagram for the title: our header stripped and the sender reported by
// its token. Returns -1 with t_last_error set, like recvfrom.
int ReceiveDatagram(Sock& s, uint8_t* buf, uint32_t len, TitleAddr* from) {
  thread_local std::vector<uint8_t> scratch(65536);
  const XnAddr local = LocalXnAddr();
  for (;;) {
    sockaddr_in src{};
    socklen_t src_len = sizeof(src);
    const int n = int(recvfrom(s.fd, reinterpret_cast<char*>(scratch.data()), int(scratch.size()), 0,
                               reinterpret_cast<sockaddr*>(&src), &src_len));
    if (n < 0) {
      t_last_error = NativeError();
#if defined(_WIN32)
      // A port unreachable reply to an earlier send; not the title's business.
      if (t_last_error == 10054) continue;
#endif
      return -1;
    }
    XnAddr sender;
    Kid kid{};
    uint32_t sequence = 0;
    uint32_t from_addr = ntohl(src.sin_addr.s_addr);
    uint16_t from_port = ntohs(src.sin_port);
    const uint8_t* payload = scratch.data();
    uint32_t payload_size = uint32_t(n);
    bool relayed = false;
    if (n > int(kRelayHeaderSize) && std::memcmp(payload, "RXRL", 4) == 0) {
      relayed = true;
      from_port = uint16_t((payload[14] << 8) | payload[15]);  // the sender's title port
      payload += kRelayHeaderSize;
      payload_size -= uint32_t(kRelayHeaderSize);
    }
    uint16_t sender_title_port = 0;
    const size_t header_size = ParseHeader(payload, payload_size, &sender, &kid, &sequence, &sender_title_port);
    const bool from_peer = header_size != 0;
    bool deliver = from_peer || !relayed;
    if (deliver && from_peer) {
      if (sender.SameMachine(local)) {
        deliver = false;  // our own broadcast
      } else {
        const uint32_t token = TokenForReceived(sender, kid);
        // Noted even for a copy the relay already delivered: it still shows
        // where the peer's socket is reached directly.
        if (!relayed && !IsLocalAddress(src.sin_addr.s_addr)) {
          NoteObserved(token, src.sin_addr.s_addr, sender_title_port, ntohs(src.sin_port));
        }
        if (IsDuplicate(token, sequence)) {
          deliver = false;
        } else {
          const uint16_t offset = sender.port_online >= kBasePort ? uint16_t(sender.port_online - kBasePort) : 0;
          from_addr = token;
          // The sender's title port, which a router may have rewritten on the way.
          if (!relayed) from_port = sender_title_port ? sender_title_port : (from_port >= offset ? uint16_t(from_port - offset) : from_port);
          payload += header_size;
          payload_size -= uint32_t(header_size);
        }
      }
    }
    if (deliver) {
      const uint32_t copy = std::min(payload_size, len);
      std::memcpy(buf, payload, copy);
      if (from) *from = {from_port, from_addr};
      return int(copy);
    }
    // Dropped one. Titles only read after select() said there's data and
    // treat an error then as fatal, so hand over an empty datagram when
    // nothing else is waiting.
    if (!Readable(s.fd, 0)) {
      if (from) *from = {};
      return 0;
    }
  }
}

// ---------------------------------------------------- socket operations --

namespace {

uint32_t g_next_handle = 0x0EA00004;

}  // namespace

uint32_t OpenSock(uint32_t type) {
  EnsureWinsock();
  auto s = std::make_shared<Sock>();
  s->type = int(type);
  if (type == 1) {
    s->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  } else {
    s->fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);  // VDP (254) is UDP underneath
  }
  if (s->fd == kBadNative) {
    t_last_error = NativeError();
    return 0;
  }
  std::lock_guard lock(g_socks_mutex);
  const uint32_t handle = g_next_handle;
  g_next_handle += 4;
  g_socks[handle] = s;
  return handle;
}

bool CloseSock(uint32_t handle) {
  std::shared_ptr<Sock> s;
  {
    std::lock_guard lock(g_socks_mutex);
    auto it = g_socks.find(handle);
    if (it == g_socks.end()) {
      t_last_error = kWsaENotSock;
      return false;
    }
    s = it->second;
    g_socks.erase(it);
  }
  CloseNative(s->fd);
  if (s->type == 2 && s->host_port) KeepReservation(s->title_port, s->host_port);
  return true;
}

void SetSockOption(Sock& s, uint32_t level, uint32_t name, int value) {
  const int v = value;
  if (level == 0xFFFF) {
    switch (name) {
      case 0x0020:  // SO_BROADCAST
        setsockopt(s.fd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&v), sizeof(v));
        break;
      case 0x1001:  // SO_SNDBUF
        setsockopt(s.fd, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&v), sizeof(v));
        break;
      case 0x1002:  // SO_RCVBUF
        setsockopt(s.fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&v), sizeof(v));
        break;
      default:
        // SO_REUSEADDR (4) is ignored on purpose: consoles never share ports,
        // and copies on one PC must not split each other's traffic. XNet's
        // own options (0x5801 and up) don't apply.
        break;
    }
  } else if (level == 6 && name == 1) {  // TCP_NODELAY
    setsockopt(s.fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&v), sizeof(v));
  }
}

void SetSockNonBlocking(Sock& s, bool on) {
  s.nonblocking = on;
  SetNonBlocking(s.fd, s.nonblocking);
}

bool BindSock(Sock& s, uint16_t title_port) {
  s.title_port = title_port;
  // Always ANY: a socket bound to one address doesn't get broadcasts on
  // Windows. Non-zero ports move by this copy's slot offset.
  uint16_t port = title_port;
  if (port) {
    port = uint16_t(port + PortOffset());
    if (s.type == 2) ReleaseReservation(port);
  }
  const sockaddr_in addr = Native(htonl(INADDR_ANY), port);
  if (bind(s.fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    t_last_error = NativeError();
    if (t_last_error == kWsaEAddrInUse) {
      // Another socket of this copy, another copy or another program holds the
      // port: the title's bind fails as it would on a console whose port is
      // taken, and the title goes on without that socket.
      RG_WARN("Rexglue Guide: port {} (the title's {}, {}) is already in use on this PC, so the title's socket can't bind it{}", port, title_port, s.type == 1 ? "stream" : "datagram", g_slots_full ? std::format(": all {} System Link port slots were taken by other copies when this one started", kSlotCount) : std::string());
    } else {
      RG_ERROR("Rexglue Guide: bind to port {} failed ({})", port, t_last_error);
    }
    return false;
  }
  sockaddr_in bound{};
  socklen_t len = sizeof(bound);
  getsockname(s.fd, reinterpret_cast<sockaddr*>(&bound), &len);
  s.host_port = ntohs(bound.sin_port);
  if (title_port) {
    // Said once a run: the log hook is not set yet when the slot is chosen at the start.
    static std::once_flag said;
    std::call_once(said, [] { RG_INFO("Rexglue Guide: this copy's System Link ports are {} and {} (slot {})", kBasePort - 1 + PortOffset(), kBasePort + PortOffset(), PortOffset() / kSlotStride); });
  }
  if (s.nonblocking) SetNonBlocking(s.fd, true);
  if (s.type != 1 && s.title_port) StartRelayRegistration(s);
  return true;
}

bool ConnectSock(Sock& s, uint32_t addr, uint16_t port) {
  sockaddr_in to = Native(htonl(addr), port);
  if (addr == kServerToken) {
    // The title server: the RexLiveless server's XTS port, whatever port the
    // title asked for (it learns them from our own topology answer).
    const auto live = rexglue_guide::live::Snapshot();
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (!live.xts_port || live.server_host.empty() ||
        getaddrinfo(live.server_host.c_str(), nullptr, &hints, &found) != 0 || !found) {
      t_last_error = 10051;  // WSAENETUNREACH
      return false;
    }
    to = *reinterpret_cast<sockaddr_in*>(found->ai_addr);
    to.sin_port = htons(live.xts_port);
    freeaddrinfo(found);
    s.to_title_server = true;
    return ConnectTitleServer(s, to);
  }
  if (connect(s.fd, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) {
    t_last_error = NativeError();
    // In progress, nonblocking: Linux says EINPROGRESS where Winsock, and so
    // the title, says WSAEWOULDBLOCK.
    if (t_last_error == kWsaEInProgress) t_last_error = kWsaEWouldBlock;
    return false;
  }
  return true;
}

// --------------------------------------------------------------- public --

void XnAddr::Read(const uint8_t* g) {
  std::memcpy(&ina, g, 4);
  std::memcpy(&ina_online, g + 4, 4);
  port_online = uint16_t((g[8] << 8) | g[9]);
  std::memcpy(enet, g + 10, 6);
  std::memcpy(online, g + 16, 20);
}

void XnAddr::Write(uint8_t* g) const {
  std::memcpy(g, &ina, 4);
  std::memcpy(g + 4, &ina_online, 4);
  g[8] = uint8_t(port_online >> 8);
  g[9] = uint8_t(port_online);
  std::memcpy(g + 10, enet, 6);
  std::memcpy(g + 16, online, 20);
}

bool XnAddr::SameMachine(const XnAddr& o) const {
  return port_online == o.port_online && std::memcmp(enet, o.enet, 6) == 0;
}

uint32_t XnAddr::Alternate(int index) const {
  if (index < 0 || index >= kAlternates) return 0;
  uint32_t ip = 0;
  std::memcpy(&ip, online + 12 + index * 4, 4);
  return ip;
}

uint64_t XnAddr::Xuid() const {
  if (std::memcmp(online, "RXLV", 4) != 0) return 0;
  uint64_t x = 0;
  for (int i = 0; i < 8; ++i) x = (x << 8) | online[4 + i];
  return x;
}

uint16_t PortOffset() {
  std::lock_guard lock(g_offset_mutex);
  if (g_offset_resolved) return g_offset;
  g_offset_resolved = true;
  EnsureWinsock();
  for (uint16_t slot = 0; slot < kSlotCount; ++slot) {
    const uint16_t offset = uint16_t(slot * kSlotStride);
    const native_t a = ReservePort(uint16_t(kBasePort - 1 + offset));
    const native_t b = a == kBadNative ? kBadNative : ReservePort(uint16_t(kBasePort + offset));
    if (a != kBadNative && b != kBadNative) {
      g_reservations[uint16_t(kBasePort - 1 + offset)] = a;
      g_reservations[uint16_t(kBasePort + offset)] = b;
      g_offset = offset;
      RG_INFO("Rexglue Guide: System Link port offset {} (slot {})", offset, slot);
      return g_offset;
    }
    if (a != kBadNative) CloseNative(a);
  }
  g_slots_full = true;
  RG_WARN("Rexglue Guide: every System Link port slot is taken; using offset 0");
  return g_offset;
}

XnAddr LocalXnAddr() {
  XnAddr a;
  const Interfaces interfaces = LocalInterfaces();
  // The adapter that routes to the internet; without one (a LAN or a VPN with no internet) the first adapter there is.
  uint32_t lan = LanAddress();
  if (!lan && !interfaces.addresses.empty()) lan = interfaces.addresses.front();
  a.ina = lan ? lan : htonl(INADDR_LOOPBACK);
  const auto live = live::Snapshot();
  if (!live.public_ip.empty()) inet_pton(AF_INET, live.public_ip.c_str(), &a.ina_online);
  a.port_online = uint16_t(kBasePort + PortOffset());
  // Locally administered MAC, unique per machine and port slot.
  const uint64_t mac = MachineHash() ^ (uint64_t(PortOffset()) * 0xD1B54A32D192ED03ULL);
  for (int i = 0; i < 6; ++i) a.enet[i] = uint8_t(mac >> (i * 8));
  a.enet[0] = uint8_t((a.enet[0] & 0xFC) | 0x02);
  // The RexLiveless account, so peers can tell who an address belongs to.
  if (live.signed_in) {
    std::memcpy(a.online, "RXLV", 4);
    for (int i = 0; i < 8; ++i) a.online[4 + i] = uint8_t(live.me.xuid >> (56 - 8 * i));
  }
  // The other adapters (a VPN's virtual LAN, a second network), lowest first so the address is the same every time.
  std::vector<uint32_t> others;
  for (uint32_t ip : interfaces.addresses) {
    if (ip != a.ina && (ntohl(ip) >> 24) != 127) others.push_back(ip);
  }
  std::sort(others.begin(), others.end());
  for (int i = 0; i < XnAddr::kAlternates && i < int(others.size()); ++i) std::memcpy(a.online + 12 + i * 4, &others[size_t(i)], 4);
  return a;
}

}  // namespace rexglue_guide::net
