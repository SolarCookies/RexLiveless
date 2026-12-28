// A title's achievements from its SPA: see native_title.h.

#include "native_title.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "xdbf.h"

namespace rexglue_guide::native::title {

namespace {

struct State {
  std::vector<TitleAchievement> achievements;
  std::map<uint32_t, std::string> icons;  // by achievement
};

State& Get() {
  static State state;
  return state;
}

}  // namespace

// The XACH table: {magic, version, size, u16 count}, then 36 bytes for each achievement: u16 id, the string ids of its
// name, its description and its description while locked, u32 picture, u16 gamerscore, and flags.
void SetSpa(const std::vector<uint8_t>& bytes) {
  constexpr uint64_t kXach = 0x58414348;
  constexpr size_t kHeader = 14, kEntry = 36;
  State& state = Get();
  state = {};
  const Xdbf xdbf(bytes);
  size_t size = 0;
  const uint8_t* const table = xdbf.valid() ? xdbf.Entry(Xdbf::kMetadata, kXach, &size) : nullptr;
  if (!table || size < kHeader) {
    return;
  }
  const uint32_t language = xdbf.DefaultLanguage();
  const uint32_t count = Load16(table + 12);
  for (uint32_t i = 0; i < count && kHeader + (i + 1) * kEntry <= size; ++i) {
    const uint8_t* const entry = table + kHeader + i * kEntry;
    TitleAchievement achievement;
    achievement.id = Load16(entry);
    achievement.label = xdbf.String(language, Load16(entry + 2));
    achievement.description = xdbf.String(language, Load16(entry + 4));
    achievement.locked_description = xdbf.String(language, Load16(entry + 6));
    achievement.gamerscore = Load16(entry + 12);
    size_t picture_size = 0;
    if (const uint8_t* const picture = xdbf.Entry(Xdbf::kImage, Load32(entry + 8), &picture_size)) {
      state.icons[achievement.id].assign(reinterpret_cast<const char*>(picture), picture_size);
    }
    state.achievements.push_back(std::move(achievement));
  }
}

const std::vector<TitleAchievement>& Achievements() {
  return Get().achievements;
}

std::string AchievementIcon(uint32_t id) {
  const auto icon = Get().icons.find(id);
  return icon != Get().icons.end() ? icon->second : std::string();
}

}  // namespace rexglue_guide::native::title
