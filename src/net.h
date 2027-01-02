#pragma once
// Sockets and XNet for titles (net.cpp). Exposed to the rest of the Guide for
// LIVE sessions, the relay and the title server.

#include <cstdint>
#include <functional>
#include <string>

namespace rexglue_guide::net {

// XNADDR as titles see it (36 bytes in guest memory). Addresses are in
// network byte order as stored; port_online is a host-order number.
struct XnAddr {
  uint32_t ina = 0;
  uint32_t ina_online = 0;
  uint16_t port_online = 0;
  uint8_t enet[6] = {};
  uint8_t online[20] = {};

  void Read(const uint8_t* guest);
  void Write(uint8_t* guest) const;
  bool SameMachine(const XnAddr& o) const;  // same instance, by enet + port
  uint64_t Xuid() const;                    // RexLiveless account carried in online[], or 0
  // The instance's other adapters' IPv4 addresses (network order, 0 for none), carried in online[12..19]: a peer on a
  // VPN's virtual LAN or a second network reaches it there when ina (the adapter that routes to the internet) is not on
  // a network they share.
  static constexpr int kAlternates = 2;
  uint32_t Alternate(int index) const;
};

XnAddr LocalXnAddr();

// Tells this machine from others whose host has the same name (every Steam Deck
// is "steamdeck", most phones "localhost"), who otherwise take each other for
// themselves: any text that is this machine's own and stays the same. Before
// the first call that needs an address.
void SetMachineId(std::string id);

// Port offset of this instance (System Link ports + offset). Automatic slot
// 0, 10, ... 70 so copies on one PC don't collide.
uint16_t PortOffset();

}  // namespace rexglue_guide::net
