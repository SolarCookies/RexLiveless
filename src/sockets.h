#pragma once
// What the sockets need of the system before they work, and what it says of its network: the one place where that
// differs between Windows, the Switch and the systems with POSIX sockets.

#include <cstdint>
#include <string>
#include <vector>

namespace rexglue_guide {

// Makes the system's sockets ready, once. Before the first socket or name lookup; any thread.
void EnsureSockets();

// An IPv4 address of this device: in network byte order, with the length of its network's prefix.
struct Adapter {
  uint32_t address = 0;
  uint32_t prefix = 0;
};

// The addresses of the adapters that are up, loopback left out.
std::vector<Adapter> ActiveAdapters();

// The device's name on its network. Not its own everywhere: every Steam Deck is "steamdeck", most phones "localhost".
std::string HostName();

}  // namespace rexglue_guide
