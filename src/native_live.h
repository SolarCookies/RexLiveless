#pragma once
// The native host's Live (native.h StartLive and the rest), driven by the host's Frame and Shutdown.

namespace rexglue_guide::native::live {

// Whether the host is installed (native.h Install, until Shutdown). Defined in native_host.cpp.
bool HostInstalled();

// The backend moved on to the frame's clock, its answers given. From Frame.
void Update(float dt);

// The backend stopped: every request still waiting answered with nothing. From Shutdown.
void Stop();

}  // namespace rexglue_guide::native::live
