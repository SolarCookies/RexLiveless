#pragma once
// What the sockets and XNet core (net.cpp) shares with the two ways a title
// reaches it: the rexglue runtime's imports (net_xam.cpp) and a native host's
// calls (native_net.cpp, native.h). Internal to RexLiveless.

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
using native_t = SOCKET;
constexpr native_t kBadNative = INVALID_SOCKET;
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using native_t = int;
constexpr native_t kBadNative = -1;
#endif

#include "net.h"

// For TCP sends. On Linux a send on a connection the far end has closed
// raises SIGPIPE, which ends the process without a word; with MSG_NOSIGNAL it
// fails with EPIPE instead, as Winsock's does.
#if defined(_WIN32)
constexpr int kSendFlags = 0;
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

namespace rexglue_guide::net {

// ------------------------------------------------------------- platform --

// Winsock error codes, which is what titles expect.
inline constexpr uint32_t kWsaEWouldBlock = 10035;
inline constexpr uint32_t kWsaEInProgress = 10036;
inline constexpr uint32_t kWsaENotSock = 10038;
inline constexpr uint32_t kWsaEMsgSize = 10040;
inline constexpr uint32_t kWsaEInval = 10022;
inline constexpr uint32_t kWsaEAddrInUse = 10048;
inline constexpr uint32_t kWsaENotConn = 10057;
inline constexpr uint32_t kWsaIoPending = 997;
inline constexpr uint32_t kWsaIoIncomplete = 996;

// The last error of the calling thread's socket call (WSAGetLastError).
extern thread_local uint32_t t_last_error;

void EnsureWinsock();
uint32_t NativeError();
void CloseNative(native_t s);
void SetNonBlocking(native_t s, bool on);
bool Readable(native_t s, int timeout_ms);

// The System Link port this copy reserved for its slot, given up when a title
// socket binds it.
void ReleaseReservation(uint16_t port);
// A System Link port of this copy's slot reserved again once the title socket
// that held it closes, so another copy starting while this one has System Link
// sockets closed (between sessions) can't take the slot from under it.
void KeepReservation(uint16_t title_port, uint16_t port);

// --------------------------------------------------------------- tokens --

// A peer as the title addresses it: an instance and a session key (XNKID).
using Kid = std::array<uint8_t, 8>;

// Where one of a peer's title sockets is heard from: its title port, and the
// port its router gave that socket outside (which a NAT need not keep).
struct ObservedPort {
  uint16_t title_port = 0;
  uint16_t port = 0;
};

struct Peer {
  XnAddr addr;
  Kid kid{};
  uint32_t observed_ip = 0;  // where its datagrams actually come from
  std::array<ObservedPort, 4> observed_ports{};
};

Kid ReadKid(const uint8_t* p);
// The IN_ADDR (0xAB0000nn) the title addresses a peer by, for an instance and
// a session key, handed out now if new.
uint32_t TokenFor(const XnAddr& addr, const Kid& kid);
bool LookupToken(uint32_t token, Peer* out);

// TCP to the title server: XNetServerToInAddr hands out this IN_ADDR.
inline constexpr uint32_t kServerToken = 0xAC000001;

// --------------------------------------------------------------- sockets --

struct Overlapped;  // an overlapped TCP request (net_xam.cpp)

struct Sock {
  native_t fd = kBadNative;
  int type = 0;  // 1 stream, 2 datagram
  bool nonblocking = false;
  uint16_t title_port = 0;
  uint16_t host_port = 0;
  bool to_title_server = false;
  std::mutex io_mutex;
  std::deque<std::shared_ptr<Overlapped>> pending;  // overlapped TCP I/O
};

extern std::mutex g_socks_mutex;
extern std::unordered_map<uint32_t, std::shared_ptr<Sock>> g_socks;

std::shared_ptr<Sock> FindSock(uint32_t handle);

// A title socket of the console's type (1 stream, else datagram: VDP is UDP
// underneath): its handle, or 0 with t_last_error set.
uint32_t OpenSock(uint32_t type);
// Closed and forgotten; false (t_last_error set) when there is no such socket.
bool CloseSock(uint32_t handle);
// setsockopt with the console's level and option numbers; the ones that don't
// apply on a PC are ignored.
void SetSockOption(Sock& s, uint32_t level, uint32_t name, int value);
void SetSockNonBlocking(Sock& s, bool on);
// bind to the title's port (moved by this copy's slot offset); false with
// t_last_error set.
bool BindSock(Sock& s, uint16_t title_port);
// connect to an address as the title gives it (the title server's token
// included); false with t_last_error set.
bool ConnectSock(Sock& s, uint32_t addr, uint16_t port);

// A sockaddr_in as the title gives it: the port, and the IPv4 address read
// big-endian, so a peer's token reads 0xAB......
struct TitleAddr {
  uint16_t port = 0;
  uint32_t addr = 0;
};

sockaddr_in Native(uint32_t ip_net, uint16_t port);

// A datagram for a peer (by its token), a broadcast, or a plain address: the
// bytes sent, or -1 with t_last_error set.
int SendDatagram(Sock& s, const uint8_t* data, uint32_t size, const TitleAddr& to);
// One datagram for the title, our header stripped and the sender given as the
// title knows it (*from): the bytes, or -1 with t_last_error set, like
// recvfrom.
int ReceiveDatagram(Sock& s, uint8_t* buf, uint32_t len, TitleAddr* from);

}  // namespace rexglue_guide::net
