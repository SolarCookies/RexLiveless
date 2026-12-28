#include "sockets.h"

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
#elif defined(__SWITCH__)
#include <switch.h>
#else
#include <bit>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>
#endif

namespace rexglue_guide {

#if defined(_WIN32)

void EnsureSockets() {
  static const bool started = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  (void)started;
}

std::vector<Adapter> ActiveAdapters() {
  std::vector<Adapter> adapters;
  ULONG size = 15000;
  std::vector<uint8_t> buffer(size);
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG result = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
  if (result == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    result = GetAdaptersAddresses(AF_INET, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
  }
  if (result != NO_ERROR) return adapters;
  for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    for (auto* unicast = a->FirstUnicastAddress; unicast; unicast = unicast->Next) {
      const auto* address = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
      if (address && address->sin_family == AF_INET && address->sin_addr.s_addr) adapters.push_back({address->sin_addr.s_addr, unicast->OnLinkPrefixLength});
    }
  }
  return adapters;
}

std::string HostName() {
  char name[256] = {};
  DWORD length = sizeof(name);
  GetComputerNameA(name, &length);
  return name;
}

#elif defined(__SWITCH__)

// The console's sockets and its network service (nifm), which says what the adapter's address is. Each call that waits
// holds a session of the sockets' service, and the server's calls, the title server's and the game's own come from
// different threads, so there are more of them than the library's three.
void EnsureSockets() {
  static const bool started = [] {
    SocketInitConfig config = *socketGetDefaultInitConfig();
    config.num_bsd_sessions = 8;
    const bool sockets = R_SUCCEEDED(socketInitialize(&config));
    return R_SUCCEEDED(nifmInitialize(NifmServiceType_User)) && sockets;
  }();
  (void)started;
}

std::vector<Adapter> ActiveAdapters() {
  EnsureSockets();
  u32 address = 0, mask = 0, gateway = 0, first_dns = 0, second_dns = 0;
  if (R_FAILED(nifmGetCurrentIpConfigInfo(&address, &mask, &gateway, &first_dns, &second_dns)) || address == 0) return {};
  return {{address, uint32_t(__builtin_popcount(mask))}};
}

std::string HostName() {
  return "switch";
}

#else

void EnsureSockets() {}

std::vector<Adapter> ActiveAdapters() {
  std::vector<Adapter> adapters;
  ifaddrs* found = nullptr;
  if (getifaddrs(&found) != 0) return adapters;
  for (const ifaddrs* it = found; it; it = it->ifa_next) {
    if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
    if (!(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
    const uint32_t mask = it->ifa_netmask ? reinterpret_cast<const sockaddr_in*>(it->ifa_netmask)->sin_addr.s_addr : 0;
    adapters.push_back({reinterpret_cast<const sockaddr_in*>(it->ifa_addr)->sin_addr.s_addr, uint32_t(std::popcount(mask))});
  }
  freeifaddrs(found);
  return adapters;
}

std::string HostName() {
  char name[256] = {};
  gethostname(name, sizeof(name) - 1);
  return name;
}

#endif

}  // namespace rexglue_guide
