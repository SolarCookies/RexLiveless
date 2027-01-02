#pragma once
// The title as a native host's Guide shows it: its achievements and their
// pictures, from the SPA the host gave (native.h stats::SetSpa).

#include <cstdint>
#include <string>
#include <vector>

#include "guide_host.h"

namespace rexglue_guide::native::title {

// Reads the achievements of a title's SPA; none when it has no table of them.
void SetSpa(const std::vector<uint8_t>& xdbf);

// In the SPA's order, each as locked: which are unlocked is the account's.
const std::vector<TitleAchievement>& Achievements();
// An achievement's picture (PNG), or empty.
std::string AchievementIcon(uint32_t id);

}  // namespace rexglue_guide::native::title
