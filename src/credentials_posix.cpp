// Credentials on Linux and Apple's systems (credentials.h): a file each, in a folder of the player's own data that only
// they can open:
//
//   Linux  $XDG_DATA_HOME/RexLiveless, else ~/.local/share/RexLiveless
//   Apple  ~/Library/Application Support/RexLiveless

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#include "credentials.h"

namespace rexglue_guide::credentials {

namespace {

// Empty when the player has no home folder.
std::filesystem::path Folder() {
#if !defined(__APPLE__)
  if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data == '/') return std::filesystem::path(data) / "RexLiveless";
#endif
  const char* home = std::getenv("HOME");
  if (!home || *home != '/') return {};
#if defined(__APPLE__)
  return std::filesystem::path(home) / "Library" / "Application Support" / "RexLiveless";
#else
  return std::filesystem::path(home) / ".local" / "share" / "RexLiveless";
#endif
}

// Empty for a name that isn't one of ours (hex digits): account.json can be edited, and names no other file this way.
std::filesystem::path FileOf(const std::string& name) {
  const auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); };
  const std::filesystem::path folder = Folder();
  if (folder.empty() || name.empty() || !std::all_of(name.begin(), name.end(), hex)) return {};
  return folder / name;
}

bool WriteAll(int fd, const std::string& text) {
  for (size_t at = 0; at < text.size();) {
    const ssize_t n = write(fd, text.data() + at, text.size() - at);
    if (n <= 0) return false;
    at += size_t(n);
  }
  return true;
}

}  // namespace

bool Save(const std::string& name, const std::string&, const std::string& secret) {
  const std::filesystem::path file = FileOf(name);
  if (file.empty()) return false;
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  if (ec || chmod(file.parent_path().c_str(), S_IRWXU) != 0) return false;
  // Made for the player alone from the start, so there is no moment when others could open it.
  const int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
  if (fd < 0) return false;
  const bool written = WriteAll(fd, secret);
  const bool kept = close(fd) == 0 && written;
  if (!kept) Erase(name);
  return kept;
}

std::string Load(const std::string& name) {
  const std::filesystem::path path = FileOf(name);
  if (path.empty()) return {};
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

void Erase(const std::string& name) {
  std::error_code ec;
  if (const std::filesystem::path file = FileOf(name); !file.empty()) std::filesystem::remove(file, ec);
}

}  // namespace rexglue_guide::credentials
