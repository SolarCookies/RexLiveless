// A native host's online play (native.h net and sessions): the same sockets, XNet, relay and sessions a recompiled
// title reaches through its imports (net.cpp, live_sessions.cpp), called directly. Values cross here between the
// host's byte order and the console's, which the sessions keep on the server.

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "live.h"
#include "live_sessions.h"
#include "net_internal.h"
#include "rexglue_guide/native.h"

namespace rexglue_guide::native {

namespace {

constexpr uint8_t kTypeUnicode = 4;
constexpr uint8_t kTypeBinary = 6;

// The XUSER_DATA types a console keeps in 32 bits (int32, float); the other numeric ones take 64.
bool Is32BitType(uint8_t type) {
  return type == 1 || type == 5;
}

void StoreBE(uint8_t* p, uint64_t value, size_t size) {
  for (size_t i = 0; i < size; ++i) p[i] = uint8_t(value >> (8 * (size - 1 - i)));
}

uint64_t LoadBE(const uint8_t* p, size_t size) {
  uint64_t value = 0;
  for (size_t i = 0; i < size; ++i) value = (value << 8) | p[i];
  return value;
}

// A property as the console keeps it: a number big-endian in the union, a string UTF-16BE with its terminator.
std::vector<uint8_t> ConsoleBytes(const sessions::Property& property) {
  std::vector<uint8_t> bytes;
  if (property.type == kTypeUnicode) {
    for (char16_t c : property.text) {
      bytes.push_back(uint8_t(c >> 8));
      bytes.push_back(uint8_t(c));
    }
    bytes.push_back(0);
    bytes.push_back(0);
  } else if (property.type == kTypeBinary) {
    bytes = property.blob;
  } else {
    const size_t size = Is32BitType(property.type) ? 4 : 8;
    bytes.resize(size);
    StoreBE(bytes.data(), property.value, size);
  }
  return bytes;
}

rexglue_guide::sessions::Property CoreProperty(const sessions::Property& property) {
  rexglue_guide::sessions::Property core{property.id, property.type, {}, {}};
  const std::vector<uint8_t> bytes = ConsoleBytes(property);
  if (property.type == kTypeUnicode || property.type == kTypeBinary) {
    core.data = bytes;
  } else {
    std::memcpy(core.value.data(), bytes.data(), bytes.size());
  }
  return core;
}

sessions::Property HostProperty(const rexglue_guide::sessions::Property& core) {
  sessions::Property property{core.id, core.type, 0, {}, {}};
  if (core.type == kTypeUnicode) {
    for (size_t i = 0; i + 1 < core.data.size(); i += 2) {
      const char16_t c = char16_t((core.data[i] << 8) | core.data[i + 1]);
      if (c == 0) break;
      property.text.push_back(c);
    }
  } else if (core.type == kTypeBinary) {
    property.blob = core.data;
  } else {
    property.value = Is32BitType(core.type) ? LoadBE(core.value.data(), 4) : LoadBE(core.value.data(), 8);
  }
  return property;
}

sessions::Found HostFound(const rexglue_guide::sessions::Found& core) {
  sessions::Found found;
  found.info = core.info;
  found.open_public = core.open_public;
  found.open_private = core.open_private;
  found.filled_public = core.filled_public;
  found.filled_private = core.filled_private;
  for (const auto& p : core.properties) found.properties.push_back(HostProperty(p));
  found.contexts = core.contexts;
  return found;
}

}  // namespace

bool IsFriend(uint64_t xuid) {
  const LiveSnapshot s = rexglue_guide::live::Snapshot();
  return std::any_of(s.friends.begin(), s.friends.end(), [xuid](const Friend& f) { return f.profile.xuid == xuid; });
}

// ----------------------------------------------------------------------------------------------------------- net --

namespace net {

using rexglue_guide::net::FindSock;
using rexglue_guide::net::t_last_error;

void SetMachineId(std::string id) {
  rexglue_guide::net::SetMachineId(std::move(id));
}

uint32_t OpenSocket(uint32_t type) {
  return rexglue_guide::net::OpenSock(type);
}

bool CloseSocket(uint32_t socket) {
  return rexglue_guide::net::CloseSock(socket);
}

bool SetSocketOption(uint32_t socket, uint32_t level, uint32_t option, int value) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return false;
  }
  rexglue_guide::net::SetSockOption(*s, level, option, value);
  return true;
}

bool SetSocketNonBlocking(uint32_t socket, bool on) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return false;
  }
  rexglue_guide::net::SetSockNonBlocking(*s, on);
  return true;
}

bool BindSocket(uint32_t socket, uint16_t port) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return false;
  }
  return rexglue_guide::net::BindSock(*s, port);
}

int SocketReadable(uint32_t socket, int timeout_ms) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return -1;
  }
  return rexglue_guide::net::Readable(s->fd, timeout_ms) ? 1 : 0;
}

int SendTo(uint32_t socket, const void* data, uint32_t size, uint32_t address, uint16_t port) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return -1;
  }
  const auto* bytes = static_cast<const uint8_t*>(data);
  if (s->type == 1) {
    const int n = int(send(s->fd, reinterpret_cast<const char*>(bytes), int(size), kSendFlags));
    if (n < 0) t_last_error = rexglue_guide::net::NativeError();
    return n;
  }
  return rexglue_guide::net::SendDatagram(*s, bytes, size, {port, address});
}

int ReceiveFrom(uint32_t socket, void* buffer, uint32_t size, uint32_t* address, uint16_t* port) {
  auto s = FindSock(socket);
  if (!s) {
    t_last_error = rexglue_guide::net::kWsaENotSock;
    return -1;
  }
  auto* bytes = static_cast<uint8_t*>(buffer);
  rexglue_guide::net::TitleAddr from;
  int n;
  if (s->type == 1) {
    n = int(recv(s->fd, reinterpret_cast<char*>(bytes), int(size), 0));
    if (n < 0) t_last_error = rexglue_guide::net::NativeError();
  } else {
    n = rexglue_guide::net::ReceiveDatagram(*s, bytes, size, &from);
  }
  if (n >= 0) {
    if (address) *address = from.addr;
    if (port) *port = from.port;
  }
  return n;
}

uint32_t LastError() {
  return t_last_error;
}

uint32_t GetTitleXnAddr(XnAddr* address) {
  constexpr uint32_t kEthernet = 0x02, kStatic = 0x04, kOnline = 0x80;
  const rexglue_guide::net::XnAddr local = rexglue_guide::net::LocalXnAddr();
  if (address) local.Write(address->data());
  uint32_t flags = kEthernet | kStatic;
  if (local.ina_online && rexglue_guide::live::Snapshot().signed_in) flags |= kOnline;
  return flags;
}

uint32_t XnAddrToInAddr(const XnAddr& address, const XnKid* kid) {
  rexglue_guide::net::XnAddr addr;
  addr.Read(address.data());
  return rexglue_guide::net::TokenFor(addr, rexglue_guide::net::ReadKid(kid ? kid->data() : nullptr));
}

bool InAddrToXnAddr(uint32_t in_addr, XnAddr* address, XnKid* kid) {
  rexglue_guide::net::Peer peer;
  if (!rexglue_guide::net::LookupToken(in_addr, &peer)) return false;
  if (address) peer.addr.Write(address->data());
  if (kid) std::memcpy(kid->data(), peer.kid.data(), kid->size());
  return true;
}

std::vector<QosAnswer> QosLookup(const std::vector<XnKid>& sessions) {
  std::vector<QosAnswer> answers(sessions.size());
  for (size_t i = 0; i < sessions.size(); ++i) rexglue_guide::sessions::FetchQos(sessions[i].data(), &answers[i].data);
  return answers;
}

void QosListen(const XnKid& session, std::vector<uint8_t> data) {
  constexpr size_t kMaxData = 1024;
  if (data.size() > kMaxData) data.resize(kMaxData);
  rexglue_guide::sessions::PublishQos(session.data(), std::move(data));
}

}  // namespace net

// ------------------------------------------------------------------------------------------------------ sessions --

namespace sessions {

uint32_t Create(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private, SessionInfo* info, uint64_t* nonce) {
  return rexglue_guide::sessions::Create(handle, flags, slots_public, slots_private, info, nonce);
}

uint32_t Modify(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private) {
  return rexglue_guide::sessions::Modify(handle, flags, slots_public, slots_private);
}

uint32_t Join(uint32_t handle, uint32_t count) {
  return rexglue_guide::sessions::Members(handle, int(count), 1);
}

uint32_t Leave(uint32_t handle, uint32_t count) {
  return rexglue_guide::sessions::Members(handle, int(count), -1);
}

uint32_t Delete(uint32_t handle) {
  return rexglue_guide::sessions::Delete(handle);
}

void SetContext(uint32_t id, uint32_t value) {
  rexglue_guide::sessions::SetContext(id, value);
}

void SetProperty(const Property& property) {
  const std::vector<uint8_t> bytes = ConsoleBytes(property);
  rexglue_guide::sessions::SetProperty(property.id, bytes.data(), uint32_t(bytes.size()));
}

uint32_t GetContext(uint32_t id) {
  return rexglue_guide::sessions::GetContext(id);
}

std::vector<Found> Search(uint32_t max_results, const std::vector<Property>& filter_properties, const std::vector<Context>& filter_contexts) {
  std::vector<rexglue_guide::sessions::Property> filters;
  for (const Property& p : filter_properties) filters.push_back(CoreProperty(p));
  std::vector<Found> found;
  for (const auto& core : rexglue_guide::sessions::Search(max_results, filters, filter_contexts)) found.push_back(HostFound(core));
  return found;
}

std::optional<Found> SearchById(const net::XnKid& kid) {
  const auto core = rexglue_guide::sessions::SearchById(kid.data());
  if (!core) return std::nullopt;
  return HostFound(*core);
}

bool SendInvite(uint64_t xuid) {
  return rexglue_guide::sessions::SendInvite(xuid);
}

std::optional<AcceptedInvite> GetAcceptedInvite() {
  const auto invite = rexglue_guide::sessions::PendingInvite();
  if (!invite) return std::nullopt;
  return AcceptedInvite{invite->inviter, invite->info};
}

}  // namespace sessions

}  // namespace rexglue_guide::native
