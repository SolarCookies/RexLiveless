#pragma once

#include "assets.h"

namespace rexglue_guide::audio {

// Plays one of the embedded Guide sounds. Those of pop-ups and message boxes use
// their own stream so they don't cut off navigation sounds.
void Play(assets::Sound sound);
// The player's choice (Preferences > Guide Sounds).
void SetEnabled(bool enabled);
// The app's: false for one that runs silent, whatever the player chose.
void SetAllowed(bool allowed);
void Shutdown();

}  // namespace rexglue_guide::audio
