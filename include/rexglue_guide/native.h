#pragma once
// RexLiveless for a decompiled title: the Guide's parts that need no rexglue runtime, for a program that is native code
// rather than a recompiled guest. CMakeLists.txt compiles this host instead of guide.h's when the project has no rexglue
// (no rexglue_setup_target), and defines REXGLUE_GUIDE_NATIVE=1 for the target.
//
// With rexglue, the Guide replaces the runtime's XAM imports, so the title calls it without knowing. A decompiled title
// has no imports to replace: its own XAM layer calls these functions directly instead.
//
//   rexglue_guide::native::Install({.create_texture = ..., .destroy_texture = ...});   // once ImGui has a context
//   rexglue_guide::native::Frame(input, dt);                                             // each frame, inside ImGui's
//   rexglue_guide::native::ShowKeyboard(request, done);                                  // XShowKeyboardUI
//   rexglue_guide::native::StartLive({.data_dir = ..., .gamertag = ..., .title_id = ...});  // signed in to Live
//   rexglue_guide::native::ReadFriends(done);                                            // XFriendsCreateEnumerator
//   rexglue_guide::native::SendCrate(to, description, data, done);                       // the title's gifts
//
// Everything here runs on the thread that builds the app's ImGui frames, except the calls marked "any thread". Every
// `done` is called from Frame (or Shutdown).

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>

#include "rexglue_guide/text_input.h"

namespace rexglue_guide::native {

// XINPUT_GAMEPAD's button bits, as FrameInput::buttons holds them.
namespace pad_button {
inline constexpr uint16_t kDpadUp = 0x0001;
inline constexpr uint16_t kDpadDown = 0x0002;
inline constexpr uint16_t kDpadLeft = 0x0004;
inline constexpr uint16_t kDpadRight = 0x0008;
inline constexpr uint16_t kStart = 0x0010;
inline constexpr uint16_t kBack = 0x0020;
inline constexpr uint16_t kLeftThumb = 0x0040;
inline constexpr uint16_t kRightThumb = 0x0080;
inline constexpr uint16_t kLeftShoulder = 0x0100;
inline constexpr uint16_t kRightShoulder = 0x0200;
inline constexpr uint16_t kA = 0x1000;
inline constexpr uint16_t kB = 0x2000;
inline constexpr uint16_t kX = 0x4000;
inline constexpr uint16_t kY = 0x8000;
}  // namespace pad_button

// One frame of the player's input, as the app has it. The app gives it rather than RexLiveless reading SDL or ImGui
// itself, so an app that records its input and plays it back gets the same text typed on every replay.
struct FrameInput {
  // The controller: XINPUT_GAMEPAD's buttons, the left stick (-1 to 1, y up) and the triggers (0 to 1). Only a game
  // controller's; a keyboard the app binds to the pad types instead while RexLiveless has the input.
  uint16_t buttons = 0;
  float lx = 0.0f, ly = 0.0f;
  float lt = 0.0f, rt = 0.0f;
  // The controller's SDL_GamepadType, for its button icons (0: Xbox's).
  int pad_type = 0;

  // The physical keyboard: the characters typed this frame (UTF-16), and the editing keys held.
  std::u16string typed;
  bool backspace = false, del = false, left = false, right = false;
  bool tab = false, shift = false, caps_lock = false;
  bool enter = false, escape = false;

  // The mouse, in ImGui's display coordinates; mouse_valid false when it is off the window or the app has it.
  bool mouse_valid = false;
  float mouse_x = 0.0f, mouse_y = 0.0f;
  bool mouse_down = false;  // the left button
};

struct Host {
  // Makes an RGBA8 texture the app's ImGui renderer draws (linear, clamped), or ImTextureID_Invalid; frees one. The
  // keyboard's button icons go through it.
  std::function<ImTextureID(uint32_t width, uint32_t height, const uint8_t* rgba)> create_texture;
  std::function<void(ImTextureID texture)> destroy_texture;
  // The ImGui draw list it draws on, asked for each frame: the one the app draws its own screens on, for an app whose
  // screenshots or recordings take only that. Unset: ImGui's foreground list.
  std::function<ImDrawList*()> draw_list;
  // The Guide's own sounds (key presses, open and close) through SDL audio. Off for an app that runs silent.
  bool sounds = true;
  // The app's log, for what RexLiveless reports (level 0 info, 1 warning, 2 error). Called from any thread. Unset:
  // nothing is logged.
  std::function<void(int level, const std::string& text)> log;
};

// Adds the Guide's fonts to the app's ImGui atlas. Call once, before the first Frame.
void ConfigureFonts(ImFontAtlas* atlas);

// Starts RexLiveless. Call once, after ConfigureFonts.
void Install(Host host);

// Stops it: a keyboard still up is cancelled, its done called with nullopt.
void Shutdown();

// Once a frame, between the app's ImGui::NewFrame and ImGui::Render: shows what is up over everything else, driven by
// `input`. `dt` is the frame's length in seconds (an app with a recorded clock gives that one).
void Frame(const FrameInput& input, float dt);

// True while RexLiveless has the input (a keyboard is up, or one is waiting to open): the app holds its own input then,
// and gives FrameInput no keyboard bound to the pad.
bool IsOpen();

// The title's text entry (XShowKeyboardUI): the on-screen keyboard, opened by the next Frame. `done` is called once,
// from a later Frame (or Shutdown), with the text, or nullopt when the player cancelled. Any thread. False when
// RexLiveless is not installed; done is not called then.
bool ShowKeyboard(TextInput request, TextInputDone done);

// Xbox Live: the player's account, friends, presence, achievements and the title's crates from a RexLiveless backend.
//
//   kMock    canned friends, its account kept in data_dir, nothing sent anywhere. Its clock is Frame's, so an app with a
//            recorded clock sees the same friends at the same frames on every replay.
//   kServer  a RexLiveless server: the account remembered in data_dir signs in at once; without one the on-screen
//            keyboard asks for a gamertag and password (a gamertag nobody has makes a new account).
//
// Everything the server keeps is kept under title_id: the player's presence ("playing"), their achievements, sessions
// and crates. A title that must stay apart from another version of the same game (a decompilation beside its
// recompilation) gives its own id here.
enum class LiveBackend { kMock, kServer };

struct LiveOptions {
  LiveBackend backend = LiveBackend::kMock;
  std::filesystem::path data_dir;  // where the backend keeps its account
  std::string gamertag;            // kMock: the account signed in. kServer: what the sign in keyboard starts from (UTF-8)
  std::string server;              // kServer: "http(s)://host:port"; empty for REXLIVELESS_SERVER, else the RexLiveless server
  uint32_t title_id = 0;           // the title being played, as the server keys it
  std::string title_name;          // its name, the player's presence while they play (UTF-8)
};

enum class LiveStatus {
  kOff,        // no StartLive
  kSigningIn,  // started, not signed in yet (the keyboard may be asking)
  kSignedIn,   // signed in (the server may still be out of reach: then it keeps trying)
  kSignedOut,  // the player cancelled the sign in
};

// The player signed in: their account's xuid and gamertag (0 and empty until signed in).
struct LivePlayer {
  uint64_t xuid = 0;
  std::string gamertag;
};

// A friend as the title's friends enumeration gives them.
struct LiveFriend {
  uint64_t xuid = 0;
  std::string gamertag;  // UTF-8, up to 15 characters
  bool online = false;
  std::string status;    // what they are doing, while online (UTF-8)
  uint32_t title_id = 0; // the title they are playing, while online
};

using FriendsDone = std::function<void(std::vector<LiveFriend> friends)>;

// An achievement the player unlocked: the title's id for it, its gamerscore and name (0 and empty when the title does
// not know them: the server fills them in from the title's records), and when (unix seconds).
struct LiveAchievement {
  uint32_t id = 0;
  uint32_t gamerscore = 0;
  std::string label;
  int64_t unlocked = 0;
};

// A crate (the title's gift to a friend) as the server hands it over.
struct LiveCrate {
  uint64_t from_xuid = 0;
  std::string from;         // the sender's gamertag
  uint64_t to_xuid = 0;
  std::string description;  // UTF-8
  std::vector<uint8_t> data;
};

using CrateSent = std::function<void(bool sent, const std::string& error)>;
using CratesReceived = std::function<void(bool ok, std::vector<LiveCrate> crates, uint32_t remaining)>;

// Signs the player in to the backend. Call once, after Install; the sign in finishes in a later Frame.
void StartLive(LiveOptions options);

// True once StartLive was called and until Shutdown: the app counts the player signed in to Live.
bool LiveStarted();
LiveStatus GetLiveStatus();
LivePlayer GetLivePlayer();

// The player's friends (the title's XFriendsCreateEnumerator): `done` is called once, from the first Frame the backend
// has them: signed in and, with a server, its first answer (or a few seconds without one). Shutdown calls it with none.
// Any thread. False without StartLive; done is not called then.
bool ReadFriends(FriendsDone done);

// The achievements the player unlocked (all of them, or the new ones: each reaches the server once). Sent when the
// server can be reached, from Frame. Any thread.
void ReportAchievements(const std::vector<LiveAchievement>& unlocked);

// A crate to a friend, kept by the server for them under title_id. `done` is called once, from a later Frame; one still
// on its way to the server at Shutdown is dropped. The mock takes every crate. Any thread. False without StartLive; done
// is not called then.
bool SendCrate(uint64_t to, const std::string& description, std::vector<uint8_t> data, CrateSent done);

// Up to `max` of the crates waiting for the player under title_id, handed over (the server forgets them), and how many
// more wait. `done` is called as SendCrate's is. The mock holds none. Any thread. False without StartLive.
bool ReceiveCrates(uint32_t max, CratesReceived done);

}  // namespace rexglue_guide::native
