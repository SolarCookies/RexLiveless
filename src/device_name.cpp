#include "device_name.h"

#include <algorithm>

#include "backend.h"
#include "sockets.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace rexglue_guide {

namespace {

#if defined(_WIN32)

// HostName (sockets.h) cuts it at 15 letters, in capitals, and isn't UTF-8.
std::string OwnName() {
  wchar_t name[256];
  DWORD length = DWORD(std::size(name));
  if (!GetComputerNameExW(ComputerNameDnsHostname, name, &length)) return {};
  char utf8[1024];
  const int size = WideCharToMultiByte(CP_UTF8, 0, name, int(length), utf8, int(sizeof(utf8)), nullptr, nullptr);
  return std::string(utf8, size_t(std::max(size, 0)));
}

#else

std::string OwnName() {
  std::string name = HostName();
  name.erase(std::find(name.begin(), name.end(), '.'), name.end());  // a Mac's ends in .local
  std::erase_if(name, [](char c) { return c < ' ' || c > '~'; });
  if (name == "steamdeck") return "Steam Deck";
  // What phones and consoles are all called.
  return name == "localhost" || name == ThisPlatform() ? std::string() : name;
}

#endif

}  // namespace

std::string DeviceName() {
  const std::string name = OwnName();
  if (!name.empty()) return name;
  const std::string_view platform = PlatformName(ThisPlatform());
  return platform.empty() ? "Device" : std::string(platform) + " device";
}

std::string_view PlatformName(std::string_view platform) {
  if (platform == "windows") return "Windows";
  if (platform == "linux") return "Linux";
  if (platform == "macos") return "Mac";
  if (platform == "android") return "Android";
  if (platform == "ios") return "iOS";
  if (platform == "switch") return "Switch";
  if (platform == "playstation") return "PlayStation";
  return {};
}

}  // namespace rexglue_guide
