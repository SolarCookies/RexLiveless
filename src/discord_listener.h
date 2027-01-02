#pragma once
// Waits for the player's browser to bring the code of a Discord sign in (guide_discord_account.cpp): a port of this machine
// alone, where the RexLiveless server sends the browser once the player has answered on Discord.
//
// The code says which answer on Discord is this Guide's. It's worth nothing without the flow's id, which only the Guide has.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace rexglue_guide {

class DiscordListener {
 public:
  DiscordListener();
  ~DiscordListener();
  DiscordListener(const DiscordListener&) = delete;
  DiscordListener& operator=(const DiscordListener&) = delete;

  // The port it listens on, which the system chose; 0 when it couldn't.
  uint16_t port() const;
  // Answers any browser that has come, without waiting. The code when one brought it, empty when the player cancelled, or
  // nullopt when none has come. It goes on listening: what came may not be the one (any page can open the address).
  std::optional<std::string> Poll();

 private:
  struct Sockets;
  std::unique_ptr<Sockets> sockets_;
};

}  // namespace rexglue_guide
