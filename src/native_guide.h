#pragma once
// The Guide in a native host: made when StartLive has the player's account
// (native_live.cpp), given each frame's input by the host (native_host.cpp).
// Called on the thread that builds the app's frames, unless marked otherwise.

#include <cstdint>

#include "backend.h"
#include "guide_host.h"
#include "rexglue_guide/guide.h"

namespace rexglue_guide::native::guide {

// One frame's input, as the Guide reads it.
struct Input {
  NavInput nav;
  KeyInput keys;
  GuideMouse mouse;
  bool toggle = false;  // its button or key was pressed: it opens, or closes
};

// Makes the Guide for player 1's account, which outlives it.
void Start(Config config, Backend& account);
void Stop();

void Frame(const Input& input, float dt, ImVec2 display, ImDrawList* list);

// The Guide or its sign-in screen is up.
bool IsUp();
// The same, or the press that closed it isn't let go of yet.
bool HoldsInput();

// The sign-in screen over the game: Create New Profile, Sign In With Existing Profile or Play Offline.
void ShowSignIn();
void SignedInToast();
void Notify(const Notification& notification);
// The player unlocked an achievement: its pop-up. Any thread.
void Unlocked(uint32_t id);

}  // namespace rexglue_guide::native::guide
