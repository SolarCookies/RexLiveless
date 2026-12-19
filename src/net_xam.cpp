// The rexglue runtime's socket and XNet imports (NetDll_*), in place of its
// own: the title's calls marshaled from guest memory onto the sockets and XNet
// core (net.cpp). Built only for a recompiled title.

#include "net_internal.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "guest.h"
#include "live.h"
#include "live_sessions.h"
#include "log.h"

using namespace rexglue_guide::guest;

namespace rexglue_guide::net {

// An overlapped TCP request: its XOVERLAPPED, its buffers in guest memory (or
// the bytes it sends) and how it ended.
struct Overlapped {
  uint32_t guest = 0;  // XOVERLAPPED*
  bool send = false;
  std::vector<std::pair<uint32_t, uint32_t>> buffers;  // guest ptr, length
  std::vector<uint8_t> data;                           // pending send bytes
  bool done = false;
  uint32_t bytes = 0;
  uint32_t error = 0;
};

namespace {

// Guest sockaddr_in: family(be16) port(be16) addr(4, network order).
TitleAddr ReadAddr(uint32_t ptr) {
  TitleAddr a;
  if (const uint8_t* p = At(ptr)) {
    a.port = Load16(p + 2);
    a.addr = Load32(p + 4);
  }
  return a;
}

void WriteAddr(uint32_t ptr, uint32_t addr, uint16_t port) {
  uint8_t* p = At(ptr);
  if (!p) return;
  Store16(p, 2);
  Store16(p + 2, port);
  Store32(p + 4, addr);
  std::memset(p + 8, 0, 8);
}

// ReceiveDatagram with the sender written to the title's sockaddr_in and its
// length, as recvfrom gives them.
int ReceiveDatagramTo(Sock& s, uint8_t* buf, uint32_t len, uint32_t from_ptr, uint32_t fromlen_ptr) {
  TitleAddr from;
  const int n = ReceiveDatagram(s, buf, len, &from);
  if (n < 0) return n;
  WriteAddr(from_ptr, from.addr, from.port);
  if (uint8_t* fl = At(fromlen_ptr)) Store32(fl, 16);
  return n;
}

// ----------------------------------------------------- overlapped (TCP) --

// Completes overlapped requests: XOVERLAPPED is InternalLow (status),
// InternalHigh (bytes), InternalContext, hEvent, ...
void FinishOverlapped(const Overlapped& o) {
  uint8_t* ov = At(o.guest);
  if (!ov) return;
  Store32(ov + 0, o.error ? o.error : 0);
  Store32(ov + 4, o.bytes);
  const uint32_t event = Load32(ov + 0xC);
  if (event) SignalEvent(event, true);
}

// Tries to make progress on a socket's oldest overlapped request.
bool PumpOverlapped(Sock& s) {
  std::lock_guard lock(s.io_mutex);
  if (s.pending.empty()) return false;
  Overlapped& o = *s.pending.front();
  if (o.send) {
    const int n = int(send(s.fd, reinterpret_cast<const char*>(o.data.data()), int(o.data.size()), kSendFlags));
    if (n < 0) {
      const uint32_t e = NativeError();
      if (e == kWsaEWouldBlock) return false;
      o.error = e;
    } else {
      o.bytes = uint32_t(n);
    }
  } else {
    uint32_t total = 0;
    for (auto& b : o.buffers) total += b.second;
    std::vector<uint8_t> tmp(total);
    const int n = int(recv(s.fd, reinterpret_cast<char*>(tmp.data()), int(total), 0));
    if (n < 0) {
      const uint32_t e = NativeError();
      if (e == kWsaEWouldBlock) return false;
      o.error = e;
    } else {
      uint32_t at = 0;
      for (auto& b : o.buffers) {
        const uint32_t c = std::min(b.second, uint32_t(n) - at);
        if (c) std::memcpy(At(b.first), tmp.data() + at, c);
        at += c;
      }
      o.bytes = uint32_t(n);
    }
  }
  o.done = true;
  FinishOverlapped(o);
  s.pending.pop_front();
  return true;
}

// Background completion of overlapped TCP I/O.
void OverlappedThread() {
  for (;;) {
    std::vector<std::shared_ptr<Sock>> busy;
    {
      std::lock_guard lock(g_socks_mutex);
      for (auto& [h, s] : g_socks) {
        std::lock_guard io(s->io_mutex);
        if (!s->pending.empty()) busy.push_back(s);
      }
    }
    if (busy.empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      continue;
    }
    fd_set rd, wr;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    native_t top = 0;
    for (auto& s : busy) {
      std::lock_guard io(s->io_mutex);
      if (s->pending.empty()) continue;
      FD_SET(s->fd, s->pending.front()->send ? &wr : &rd);
      top = std::max(top, s->fd);
    }
    timeval tv{0, 20000};
    select(int(top) + 1, &rd, &wr, nullptr, &tv);
    for (auto& s : busy) {
      while (PumpOverlapped(*s)) {
      }
    }
  }
}

void EnsureOverlappedThread() {
  static std::once_flag once;
  std::call_once(once, [] { std::thread(OverlappedThread).detach(); });
}

// ------------------------------------------------------------- select --

struct FdSet {
  std::vector<uint32_t> handles;
  void Load(uint32_t ptr) {
    handles.clear();
    const uint8_t* p = At(ptr);
    if (!p) return;
    const uint32_t count = std::min<uint32_t>(Load32(p), 64);
    for (uint32_t i = 0; i < count; ++i) handles.push_back(Load32(p + 4 + i * 4));
  }
  void Store(uint32_t ptr, const std::vector<uint32_t>& ready) const {
    uint8_t* p = At(ptr);
    if (!p) return;
    Store32(p, uint32_t(ready.size()));
    for (size_t i = 0; i < ready.size(); ++i) Store32(p + 4 + i * 4, ready[i]);
  }
};

}  // namespace

}  // namespace rexglue_guide::net

// ===================================================================== imports
// NetDll_* functions take the XNCALLER type first; the real arguments follow.

using namespace rexglue_guide::net;

namespace {

std::shared_ptr<Sock> SockArg(PPCContext& ctx, int n) {
  auto s = FindSock(Arg(ctx, n));
  if (!s) t_last_error = kWsaENotSock;
  return s;
}

constexpr uint32_t kSocketError = 0xFFFFFFFFu;

}  // namespace

// socket(af, type, protocol)
extern "C" REX_FUNC(__imp__NetDll_socket) {
  const uint32_t handle = OpenSock(Arg(ctx, 2));
  Return(ctx, handle ? handle : kSocketError);
}

// closesocket(s)
extern "C" REX_FUNC(__imp__NetDll_closesocket) {
  Return(ctx, CloseSock(Arg(ctx, 1)) ? 0 : kSocketError);
}

// shutdown(s, how)
extern "C" REX_FUNC(__imp__NetDll_shutdown) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  shutdown(s->fd, int(Arg(ctx, 2)));
  Return(ctx, 0);
}

// setsockopt(s, level, optname, optval, optlen)
extern "C" REX_FUNC(__imp__NetDll_setsockopt) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const uint32_t level = Arg(ctx, 2), name = Arg(ctx, 3);
  const uint8_t* val = At(Arg(ctx, 4));
  SetSockOption(*s, level, name, val ? int(Load32(val)) : 0);
  Return(ctx, 0);
}

// getsockopt(s, level, optname, optval, optlen*)
extern "C" REX_FUNC(__imp__NetDll_getsockopt) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const uint32_t level = Arg(ctx, 2), name = Arg(ctx, 3);
  uint8_t* val = At(Arg(ctx, 4));
  uint8_t* len = At(Arg(ctx, 5));
  int value = 0;
  if (level == 0xFFFF && name == 0x1007) {  // SO_ERROR
    socklen_t size = sizeof(value);
    getsockopt(s->fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&value), &size);
  } else if (level == 0xFFFF && (name == 0x1001 || name == 0x1002)) {
    socklen_t size = sizeof(value);
    getsockopt(s->fd, SOL_SOCKET, name == 0x1001 ? SO_SNDBUF : SO_RCVBUF, reinterpret_cast<char*>(&value), &size);
  }
  if (val) Store32(val, uint32_t(value));
  if (len) Store32(len, 4);
  Return(ctx, 0);
}

// ioctlsocket(s, cmd, argp)
extern "C" REX_FUNC(__imp__NetDll_ioctlsocket) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const uint32_t cmd = Arg(ctx, 2);
  uint8_t* arg = At(Arg(ctx, 3));
  if (cmd == 0x8004667E && arg) {  // FIONBIO
    SetSockNonBlocking(*s, Load32(arg) != 0);
  } else if (cmd == 0x4004667F && arg) {  // FIONREAD
#if defined(_WIN32)
    u_long n = 0;
    ioctlsocket(s->fd, FIONREAD, &n);
#else
    int n = 0;
    ioctl(s->fd, FIONREAD, &n);
#endif
    Store32(arg, uint32_t(n));
  }
  Return(ctx, 0);
}

// bind(s, name, namelen)
extern "C" REX_FUNC(__imp__NetDll_bind) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  Return(ctx, BindSock(*s, ReadAddr(Arg(ctx, 2)).port) ? 0 : kSocketError);
}

// connect(s, name, namelen)
extern "C" REX_FUNC(__imp__NetDll_connect) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const TitleAddr name = ReadAddr(Arg(ctx, 2));
  Return(ctx, ConnectSock(*s, name.addr, name.port) ? 0 : kSocketError);
}

// select(nfds, readfds, writefds, exceptfds, timeout)
extern "C" REX_FUNC(__imp__NetDll_select) {
  const uint32_t ptrs[3] = {Arg(ctx, 2), Arg(ctx, 3), Arg(ctx, 4)};
  FdSet sets[3];
  fd_set native[3];
  native_t top = 0;
  for (int i = 0; i < 3; ++i) {
    FD_ZERO(&native[i]);
    if (!ptrs[i]) continue;
    sets[i].Load(ptrs[i]);
    for (uint32_t h : sets[i].handles) {
      if (auto s = FindSock(h)) {
        FD_SET(s->fd, &native[i]);
        top = std::max(top, s->fd);
      }
    }
  }
  timeval tv{}, *timeout = nullptr;
  if (const uint8_t* t = At(Arg(ctx, 5))) {
    tv.tv_sec = long(Load32(t));
    tv.tv_usec = long(Load32(t + 4));
    timeout = &tv;
  }
  const int n = select(int(top) + 1, ptrs[0] ? &native[0] : nullptr, ptrs[1] ? &native[1] : nullptr,
                       ptrs[2] ? &native[2] : nullptr, timeout);
  if (n < 0) {
    t_last_error = NativeError();
    return Return(ctx, kSocketError);
  }
  uint32_t ready_total = 0;
  for (int i = 0; i < 3; ++i) {
    if (!ptrs[i]) continue;
    std::vector<uint32_t> ready;
    for (uint32_t h : sets[i].handles) {
      auto s = FindSock(h);
      if (s && FD_ISSET(s->fd, &native[i])) ready.push_back(h);
    }
    sets[i].Store(ptrs[i], ready);
    ready_total += uint32_t(ready.size());
  }
  Return(ctx, ready_total);
}

// recvfrom(s, buf, len, flags, from, fromlen*)
extern "C" REX_FUNC(__imp__NetDll_recvfrom) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  uint8_t* buf = At(Arg(ctx, 2));
  const uint32_t len = Arg(ctx, 3);
  if (s->type == 1) {
    const int n = int(recv(s->fd, reinterpret_cast<char*>(buf), int(len), 0));
    if (n < 0) t_last_error = NativeError();
    return Return(ctx, uint32_t(n));
  }
  Return(ctx, uint32_t(ReceiveDatagramTo(*s, buf, len, Arg(ctx, 5), Arg(ctx, 6))));
}

// recv(s, buf, len, flags)
extern "C" REX_FUNC(__imp__NetDll_recv) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  uint8_t* buf = At(Arg(ctx, 2));
  const uint32_t len = Arg(ctx, 3);
  if (s->type == 2) return Return(ctx, uint32_t(ReceiveDatagramTo(*s, buf, len, 0, 0)));
  const int n = int(recv(s->fd, reinterpret_cast<char*>(buf), int(len), 0));
  if (n < 0) t_last_error = NativeError();
  Return(ctx, uint32_t(n));
}

// sendto(s, buf, len, flags, to, tolen)
extern "C" REX_FUNC(__imp__NetDll_sendto) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const uint8_t* buf = At(Arg(ctx, 2));
  const uint32_t len = Arg(ctx, 3);
  if (s->type == 1 || !Arg(ctx, 5)) {
    const int n = int(send(s->fd, reinterpret_cast<const char*>(buf), int(len), kSendFlags));
    if (n < 0) t_last_error = NativeError();
    return Return(ctx, uint32_t(n));
  }
  Return(ctx, uint32_t(SendDatagram(*s, buf, len, ReadAddr(Arg(ctx, 5)))));
}

// send(s, buf, len, flags)
extern "C" REX_FUNC(__imp__NetDll_send) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  const int n = int(send(s->fd, reinterpret_cast<const char*>(At(Arg(ctx, 2))), int(Arg(ctx, 3)), kSendFlags));
  if (n < 0) t_last_error = NativeError();
  Return(ctx, uint32_t(n));
}

// WSARecv(s, WSABUF* bufs, count, DWORD* received, DWORD* flags, overlapped, routine)
extern "C" REX_FUNC(__imp__NetDll_WSARecv) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  auto o = std::make_shared<Overlapped>();
  const uint8_t* bufs = At(Arg(ctx, 2));
  for (uint32_t i = 0; bufs && i < Arg(ctx, 3); ++i) o->buffers.push_back({Load32(bufs + i * 8 + 4), Load32(bufs + i * 8)});
  o->guest = Arg(ctx, 6);
  if (uint8_t* flags = At(Arg(ctx, 5))) Store32(flags, 0);
  if (!o->guest) {
    // Blocking or nonblocking without overlapped: read now.
    uint32_t total = 0;
    for (auto& b : o->buffers) total += b.second;
    std::vector<uint8_t> tmp(total);
    const int n = int(recv(s->fd, reinterpret_cast<char*>(tmp.data()), int(total), 0));
    if (n < 0) {
      t_last_error = NativeError();
      return Return(ctx, kSocketError);
    }
    uint32_t at = 0;
    for (auto& b : o->buffers) {
      const uint32_t c = std::min(b.second, uint32_t(n) - at);
      if (c) std::memcpy(At(b.first), tmp.data() + at, c);
      at += c;
    }
    if (uint8_t* got = At(Arg(ctx, 4))) Store32(got, uint32_t(n));
    return Return(ctx, 0);
  }
  if (uint8_t* ov = At(o->guest)) Store32(ov, kWsaIoPending);
  {
    std::lock_guard lock(s->io_mutex);
    s->pending.push_back(o);
  }
  SetNonBlocking(s->fd, true);
  EnsureOverlappedThread();
  t_last_error = kWsaIoPending;
  Return(ctx, kSocketError);
}

// WSASend(s, WSABUF* bufs, count, DWORD* sent, flags, overlapped, routine)
extern "C" REX_FUNC(__imp__NetDll_WSASend) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  auto o = std::make_shared<Overlapped>();
  o->send = true;
  const uint8_t* bufs = At(Arg(ctx, 2));
  for (uint32_t i = 0; bufs && i < Arg(ctx, 3); ++i) {
    const uint32_t len = Load32(bufs + i * 8), ptr = Load32(bufs + i * 8 + 4);
    const uint8_t* data = At(ptr);
    if (data) o->data.insert(o->data.end(), data, data + len);
  }
  o->guest = Arg(ctx, 6);
  if (!o->guest) {
    const int n = int(send(s->fd, reinterpret_cast<const char*>(o->data.data()), int(o->data.size()), kSendFlags));
    if (n < 0) {
      t_last_error = NativeError();
      return Return(ctx, kSocketError);
    }
    if (uint8_t* sent = At(Arg(ctx, 4))) Store32(sent, uint32_t(n));
    return Return(ctx, 0);
  }
  if (uint8_t* ov = At(o->guest)) Store32(ov, kWsaIoPending);
  {
    std::lock_guard lock(s->io_mutex);
    s->pending.push_back(o);
  }
  SetNonBlocking(s->fd, true);
  EnsureOverlappedThread();
  t_last_error = kWsaIoPending;
  Return(ctx, kSocketError);
}

// WSASendTo(s, WSABUF* bufs, count, DWORD* sent, flags, to, tolen, overlapped, routine)
// Nuts & Bolts sends its peer traffic with this. A datagram goes at once, so
// an overlapped send completes at once too.
extern "C" REX_FUNC(__imp__NetDll_WSASendTo) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  std::vector<uint8_t> data;
  const uint8_t* bufs = At(Arg(ctx, 2));
  for (uint32_t i = 0; bufs && i < Arg(ctx, 3); ++i) {
    const uint32_t len = Load32(bufs + i * 8), ptr = Load32(bufs + i * 8 + 4);
    const uint8_t* p = At(ptr);
    if (p) data.insert(data.end(), p, p + len);
  }
  const uint32_t to = Arg(ctx, 6);
  int n;
  if (s->type == 1 || !to) {
    n = int(send(s->fd, reinterpret_cast<const char*>(data.data()), int(data.size()), kSendFlags));
    if (n < 0) t_last_error = NativeError();
  } else {
    n = SendDatagram(*s, data.data(), uint32_t(data.size()), ReadAddr(to));
  }
  if (n < 0) return Return(ctx, kSocketError);
  if (uint8_t* sent = At(Arg(ctx, 4))) Store32(sent, uint32_t(n));
  if (const uint32_t ov = Arg(ctx, 8)) {
    Overlapped o;
    o.guest = ov;
    o.bytes = uint32_t(n);
    FinishOverlapped(o);
  }
  Return(ctx, 0);
}

// WSARecvFrom(s, WSABUF* bufs, count, DWORD* received, DWORD* flags, from, int* fromlen,
//             overlapped, routine)
// Nuts & Bolts polls its peer sockets with this every frame. A datagram is
// read now: an overlapped call that finds one completes at once, and one that
// finds none fails as a nonblocking read does.
extern "C" REX_FUNC(__imp__NetDll_WSARecvFrom) {
  auto s = SockArg(ctx, 1);
  if (!s) return Return(ctx, kSocketError);
  std::vector<std::pair<uint32_t, uint32_t>> buffers;  // guest ptr, length
  uint32_t total = 0;
  const uint8_t* bufs = At(Arg(ctx, 2));
  for (uint32_t i = 0; bufs && i < Arg(ctx, 3); ++i) {
    buffers.push_back({Load32(bufs + i * 8 + 4), Load32(bufs + i * 8)});
    total += buffers.back().second;
  }
  std::vector<uint8_t> tmp(total);
  int n;
  if (s->type == 1) {
    n = int(recv(s->fd, reinterpret_cast<char*>(tmp.data()), int(total), 0));
    if (n < 0) t_last_error = NativeError();
  } else {
    n = ReceiveDatagramTo(*s, tmp.data(), total, Arg(ctx, 6), Arg(ctx, 7));
  }
  if (n < 0) return Return(ctx, kSocketError);
  uint32_t at = 0;
  for (auto& b : buffers) {
    const uint32_t c = std::min(b.second, uint32_t(n) - at);
    if (c) std::memcpy(At(b.first), tmp.data() + at, c);
    at += c;
  }
  if (uint8_t* got = At(Arg(ctx, 4))) Store32(got, uint32_t(n));
  if (uint8_t* flags = At(Arg(ctx, 5))) Store32(flags, 0);
  if (const uint32_t ov = Arg(ctx, 8)) {
    Overlapped o;
    o.guest = ov;
    o.bytes = uint32_t(n);
    FinishOverlapped(o);
  }
  Return(ctx, 0);
}

// WSAGetOverlappedResult(s, overlapped, DWORD* transferred, BOOL wait, DWORD* flags)
extern "C" REX_FUNC(__imp__NetDll_WSAGetOverlappedResult) {
  const uint8_t* ov = At(Arg(ctx, 2));
  if (!ov) {
    t_last_error = kWsaEInval;
    return Return(ctx, 0);
  }
  const bool wait = Arg(ctx, 4) != 0;
  auto s = FindSock(Arg(ctx, 1));
  for (int spins = 0; Load32(ov) == kWsaIoPending; ++spins) {
    if (!wait || !s) {
      t_last_error = kWsaIoIncomplete;
      return Return(ctx, 0);
    }
    PumpOverlapped(*s);
    if (Load32(ov) == kWsaIoPending) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (uint8_t* bytes = At(Arg(ctx, 3))) Store32(bytes, Load32(ov + 4));
  if (uint8_t* flags = At(Arg(ctx, 5))) Store32(flags, 0);
  const uint32_t status = Load32(ov);
  if (status != 0) {
    t_last_error = status;
    return Return(ctx, 0);
  }
  Return(ctx, 1);
}

// WSAGetLastError()
extern "C" REX_FUNC(__imp__NetDll_WSAGetLastError) {
  Return(ctx, t_last_error);
}

// ------------------------------------------------------------------- XNet --

// XNetGetTitleXnAddr(XNADDR*) -> XNET_GET_XNADDR_* flags
extern "C" REX_FUNC(__imp__NetDll_XNetGetTitleXnAddr) {
  const XnAddr local = LocalXnAddr();
  if (uint8_t* out = At(Arg(ctx, 1))) local.Write(out);
  uint32_t flags = 0x02 | 0x04;  // ETHERNET | STATIC
  if (local.ina_online && rexglue_guide::live::Snapshot().signed_in) flags |= 0x80;  // ONLINE
  Return(ctx, flags);
}

// XNetGetEthernetLinkStatus() -> ACTIVE | 100MBPS | FULL_DUPLEX
extern "C" REX_FUNC(__imp__NetDll_XNetGetEthernetLinkStatus) {
  Return(ctx, 0x01 | 0x02 | 0x08);
}

// XNetRandom(BYTE*, UINT) -> 0. Titles use it for session nonces and keys, so
// it comes from the OS entropy source rather than a seeded generator.
extern "C" REX_FUNC(__imp__NetDll_XNetRandom) {
  uint8_t* out = At(Arg(ctx, 1));
  const uint32_t length = Arg(ctx, 2);
  if (!out) return Return(ctx, length ? kWsaEInval : 0);
  thread_local std::random_device entropy;
  for (uint32_t i = 0; i < length; i += sizeof(uint32_t)) {
    const uint32_t word = entropy();
    std::memcpy(out + i, &word, std::min<uint32_t>(sizeof(word), length - i));
  }
  Return(ctx, 0);
}

// XNetXnAddrToInAddr(XNADDR*, XNKID*, IN_ADDR*)
extern "C" REX_FUNC(__imp__NetDll_XNetXnAddrToInAddr) {
  const uint8_t* in = At(Arg(ctx, 1));
  uint8_t* out = At(Arg(ctx, 3));
  if (!in || !out) return Return(ctx, kWsaEInval);
  XnAddr addr;
  addr.Read(in);
  Store32(out, TokenFor(addr, ReadKid(At(Arg(ctx, 2)))));
  Return(ctx, 0);
}

// XNetInAddrToXnAddr(IN_ADDR (by value), XNADDR*, XNKID*)
extern "C" REX_FUNC(__imp__NetDll_XNetInAddrToXnAddr) {
  Peer peer;
  uint8_t* out = At(Arg(ctx, 2));
  if (!out || !LookupToken(Arg(ctx, 1), &peer)) return Return(ctx, kWsaEInval);
  peer.addr.Write(out);
  if (uint8_t* kid = At(Arg(ctx, 3))) std::memcpy(kid, peer.kid.data(), peer.kid.size());
  Return(ctx, 0);
}

// XNetConnect(IN_ADDR). A peer's IN_ADDR needs no key exchange here: its
// datagrams go straight to it.
extern "C" REX_FUNC(__imp__NetDll_XNetConnect) {
  Peer peer;
  if (!LookupToken(Arg(ctx, 1), &peer)) return CallOriginal("__imp__NetDll_XNetConnect", ctx, base);
  Return(ctx, 0);
}

// XNetGetConnectStatus(IN_ADDR) -> XNET_CONNECT_STATUS_*. Titles wait for
// CONNECTED before they talk to a peer (Nuts & Bolts does); the runtime's is a
// stub that never says so.
extern "C" REX_FUNC(__imp__NetDll_XNetGetConnectStatus) {
  constexpr uint32_t kConnected = 2;
  Peer peer;
  if (!LookupToken(Arg(ctx, 1), &peer)) return CallOriginal("__imp__NetDll_XNetGetConnectStatus", ctx, base);
  Return(ctx, kConnected);
}

// XNetUnregisterInAddr(IN_ADDR)
extern "C" REX_FUNC(__imp__NetDll_XNetUnregisterInAddr) {
  Return(ctx, 0);
}

// XNetServerToInAddr(IN_ADDR server, DWORD service_id, IN_ADDR*)
extern "C" REX_FUNC(__imp__NetDll_XNetServerToInAddr) {
  RG_INFO("Rexglue Guide: XNetServerToInAddr({:08X}, service {:08X})", Arg(ctx, 1), Arg(ctx, 2));
  if (uint8_t* out = At(Arg(ctx, 3))) Store32(out, kServerToken);
  Return(ctx, 0);
}

namespace {

// XNQOS: count, pending, then 32-byte XNQOSINFO entries (TiP's poller steps
// 0x20): flags, reserved, probes xmit/recv, data len, data ptr, rtt min/med,
// up/down bits per second, 8 reserved.
std::mutex g_qos_mutex;
std::unordered_set<uint32_t> g_live_qos;

}  // namespace

// XNetQosLookup(n consoles, XNADDR**, XNKID**, XNKEY**, n gateways, IN_ADDR*,
//               DWORD* service ids, probes, bps, flags, event, XNQOS**)
extern "C" REX_FUNC(__imp__NetDll_XNetQosLookup) {
  const uint32_t consoles = Arg(ctx, 1);
  const uint32_t gateways = Arg(ctx, 5);
  const uint32_t event = Arg(ctx, 11);
  uint8_t* out = At(Arg(ctx, 12));
  const uint32_t count = std::max<uint32_t>(1, consoles + gateways);
  // Each console's listen data (what its host published), stored after the
  // entries in the same block so XNetQosRelease frees it too.
  std::vector<std::vector<uint8_t>> data(count);
  const uint8_t* kids = At(Arg(ctx, 3));
  for (uint32_t i = 0; i < consoles && kids; ++i) {
    if (const uint8_t* kid = At(Load32(kids + 4 * i))) rexglue_guide::sessions::FetchQos(kid, &data[i]);
  }
  uint32_t size = 8 + 32 * count;
  for (const auto& d : data) size += uint32_t((d.size() + 7) & ~size_t(7));
  const uint32_t qos = SystemHeapAlloc(size);
  uint8_t* q = At(qos);
  std::memset(q, 0, size);
  Store32(q, count);
  uint32_t data_at = qos + 8 + 32 * count;
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t* info = q + 8 + 32 * i;
    info[0] = 0x01 | 0x02;  // COMPLETE | TARGET_CONTACTED
    Store16(info + 2, 4);
    Store16(info + 4, 4);
    if (!data[i].empty()) {
      info[0] |= 0x08;  // DATA_RECEIVED
      Store16(info + 6, uint16_t(data[i].size()));
      Store32(info + 8, data_at);
      std::memcpy(At(data_at), data[i].data(), data[i].size());
      data_at += uint32_t((data[i].size() + 7) & ~size_t(7));
    }
    Store16(info + 12, 30);  // rtt min
    Store16(info + 14, 50);  // rtt median
    Store32(info + 16, 8 * 1024 * 1024);
    Store32(info + 20, 8 * 1024 * 1024);
  }
  {
    std::lock_guard lock(g_qos_mutex);
    g_live_qos.insert(qos);
  }
  if (out) Store32(out, qos);
  if (event) SignalEvent(event, true);
  Return(ctx, 0);
}

// XNetQosRelease(XNQOS*). Titles may release one twice; only free live ones.
extern "C" REX_FUNC(__imp__NetDll_XNetQosRelease) {
  const uint32_t qos = Arg(ctx, 1);
  {
    std::lock_guard lock(g_qos_mutex);
    if (!g_live_qos.erase(qos)) return Return(ctx, 0);
  }
  SystemHeapFree(qos);
  Return(ctx, 0);
}

// XNetQosListen(XNKID*, data, size, bps, flags). Probes never reach us, so
// the data a host sets goes to RexLiveless with its session, and joiners'
// XNetQosLookup reads it back from there.
extern "C" REX_FUNC(__imp__NetDll_XNetQosListen) {
  constexpr uint32_t kSetData = 0x04;
  const uint8_t* kid = At(Arg(ctx, 1));
  const uint8_t* data = At(Arg(ctx, 2));
  const uint32_t size = std::min<uint32_t>(Arg(ctx, 3), 1024);
  if (kid && (Arg(ctx, 5) & kSetData)) {
    rexglue_guide::sessions::PublishQos(kid, data ? std::vector<uint8_t>(data, data + size) : std::vector<uint8_t>());
  }
  Return(ctx, 0);
}
