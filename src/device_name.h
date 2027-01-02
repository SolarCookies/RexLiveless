#pragma once
// What this device is called where its player reads it: the list of devices their account is signed in on
// (guide_devices.cpp). The server keeps the name a device gives as it signs in, and shows it to nobody else.

#include <string>
#include <string_view>

namespace rexglue_guide {

// The name its owner gave it, or what it is ("Android device") when it has none of its own. UTF-8, never empty.
std::string DeviceName();

// A system as people call it, from its name in Profile::platforms; empty for one that isn't known.
std::string_view PlatformName(std::string_view platform);

}  // namespace rexglue_guide
