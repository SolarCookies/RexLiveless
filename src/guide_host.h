#pragma once
// What the Guide needs of the program it runs in, so the Guide itself is the
// same in both: the rexglue runtime's (guide_rexglue.cpp), where the title is a
// recompiled guest, and a native host's (native_guide.cpp), where the title is
// native code calling native.h.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "backend.h"
#include "imgui.h"
#include "input.h"
#include "keyboard.h"

namespace rexglue_guide {

// One of the running title's achievements.
struct TitleAchievement {
  uint32_t id = 0;
  uint32_t gamerscore = 0;
  std::string label;
  std::string description;
  std::string locked_description;  // shown until it's unlocked; may be empty
  bool unlocked = false;
};

// One frame of the mouse, in the display's coordinates.
struct GuideMouse {
  bool valid = false;  // it's over the window, and the Guide's to read
  ImVec2 pos{}, delta{};
  float wheel = 0.0f;  // notches, up positive
  bool down = false;   // the left button
  bool clicked = false, right_clicked = false;  // pressed this frame
  bool any_down = false;

  bool Moved() const { return delta.x != 0.0f || delta.y != 0.0f; }
  bool Over(ImVec2 p0, ImVec2 p1) const { return valid && pos.x >= p0.x && pos.y >= p0.y && pos.x < p1.x && pos.y < p1.y; }
};

class GuideHost {
 public:
  virtual ~GuideHost() = default;

  // accounts -----------------------------------------------------------------
  // A player's account (0-3), made the first time it's asked for.
  virtual Backend& Account(int user) = 0;
  // The same, or null while it hasn't been made.
  virtual Backend* MadeAccount(int user) const = 0;
  // The host signs player 1 in as the program starts; otherwise the Guide does.
  virtual bool SignsIn() const = 0;
  // Once a frame, first: the accounts moved on to `time` (seconds since the
  // Guide started), and whatever the title is told of them.
  virtual void Update(float time) = 0;

  // input --------------------------------------------------------------------
  // The keyboard's key for the Guide was pressed this frame.
  virtual bool GuideKeyPressed() = 0;
  // As Input::Poll (input.h).
  virtual NavInput Poll(float dt, bool text_entry, int controller) = 0;
  // The player a controller is (NavInput::guide_from), or -1.
  virtual int PlayerOf(int controller) const = 0;
  // The app's own key binds may use the Guide's letter shortcuts (Q, E, X and
  // Y), so they are off (SetKeyboardPad).
  virtual bool LettersBound() const { return false; }
  virtual GuideMouse Mouse() = 0;
  virtual KeyInput Keys() = 0;
  // Called each frame the Guide has the screen: keeps the mouse from the
  // program's own windows and, for `typing`, asks for typed characters.
  virtual void HoldInput(ImVec2 display, bool typing) = 0;

  // the title ----------------------------------------------------------------
  // Its id as the server keys it (8 hex digits), empty while none runs.
  virtual std::string TitleId() const = 0;
  virtual std::vector<TitleAchievement> Achievements() = 0;
  // An achievement's picture file (PNG), empty when it has none.
  virtual std::string AchievementIcon(uint32_t id) = 0;
  // The achievements unlocked since the last call, for their pop-ups.
  virtual std::vector<TitleAchievement> TakeUnlocks() = 0;
  // The title hears that system UI it asked for is up, or gone (XN_SYS_UI).
  virtual void TellSystemUi(bool shown) = 0;
  // Takes the player to a game invite's session. `done` is called on the
  // Guide's thread, now or in a later frame: with why not, or empty once the
  // title was told.
  virtual void AcceptInvite(const Notification& invite, std::function<void(const std::string& error)> done) = 0;

  // The program has settings for System Settings > Config (guide_config.cpp).
  virtual bool HasSettings() const = 0;
  // The warning of a server other than RexLiveless's shows over the game too,
  // rather than only while the Guide is up.
  virtual bool WarnsOverGame() const { return true; }
};

}  // namespace rexglue_guide
