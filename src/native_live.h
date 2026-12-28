#pragma once
// The native host's Live (native.h StartLive and the rest), driven by the host's Frame and Shutdown.

#include <cstdint>
#include <functional>
#include <string>

#include "native_message.h"
#include "rexglue_guide/guide.h"

namespace rexglue_guide::native::live {

// Whether the host is installed (native.h Install, until Shutdown). Defined in native_host.cpp.
bool HostInstalled();

// A message box over the app (native_message.h), opened by a later Frame once no keyboard or message box is up before
// it. False when the host is not installed (done is not called then). Any thread. Defined in native_host.cpp.
bool ShowMessage(MessageRequest request);

// The Guide's config as the host's: its textures and, when it has one, its keyboard. Defined in native_host.cpp.
Config GuideConfig();

// Takes the player to the session of a game invite: it is fetched in the background and kept as the accepted invite,
// and the app is told (LiveOptions::invite_accepted). `done` is called from a later Update (or Stop), with why it can't
// be joined, or empty.
void JoinInvite(const std::string& session, uint64_t inviter, std::function<void(const std::string& error)> done);

// The backend moved on to the frame's clock, its answers given. From Frame.
void Update(float dt);

// The backend stopped: every request still waiting answered with nothing. From Shutdown.
void Stop();

}  // namespace rexglue_guide::native::live
