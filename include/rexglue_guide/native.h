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
//   rexglue_guide::native::net::OpenSocket(2), net::SendTo(...), sessions::Create(...)   // online play
//
// Everything here runs on the thread that builds the app's ImGui frames, except the calls marked "any thread". Every
// `done` is called from Frame (or Shutdown).

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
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
  bool up = false, down = false, page_up = false, page_down = false;
  bool guide = false;  // the app's key for the Guide

  // The mouse, in ImGui's display coordinates; mouse_valid false when it is off the window or the app has it.
  bool mouse_valid = false;
  float mouse_x = 0.0f, mouse_y = 0.0f;
  bool mouse_down = false;  // the left button
  bool mouse_right_down = false;
  float mouse_wheel = 0.0f;  // turned this frame, in notches, up positive
};

struct Host {
  // Makes an RGBA8 texture the app's ImGui renderer draws (linear, clamped), or ImTextureID_Invalid; frees one. The
  // Guide's pictures and button icons go through it.
  std::function<ImTextureID(uint32_t width, uint32_t height, const uint8_t* rgba)> create_texture;
  std::function<void(ImTextureID texture)> destroy_texture;
  // The ImGui draw list it draws on, asked for each frame: the one the app draws its own screens on, for an app whose
  // screenshots or recordings take only that. Unset: ImGui's foreground list.
  std::function<ImDrawList*()> draw_list;
  // Asks the player for a text in place of the Guide's on-screen keyboard, for a system whose own fits better (a
  // console's). Called from Frame, once no other keyboard or message box is up: it waits for the player and calls `done`
  // before it returns. Unset: the Guide's keyboard.
  std::function<void(const TextInput& request, TextInputDone done)> show_keyboard;
  // Opens a web address the player chose to open, false when it can't (the Guide shows them the address then). Unset: the
  // system's browser (SDL_OpenURL).
  std::function<bool(const std::string& url)> open_url;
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

// True while RexLiveless has the input (the Guide, a keyboard or a message box is up, or one is waiting to open): the app holds its own input then,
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
//   kServer  a RexLiveless server: the account remembered in data_dir signs in at once; without one the Guide's sign-in
//            screen opens (Create New Profile, Sign In With Existing Profile or Play Offline).
//
// With either, the player has the Guide: Start and Back pressed together open it and close it, or the app's key for it
// (FrameInput::guide). Friends, messages, invites, achievements, leaderboards, the profile and signing out are there.
//
// Everything the server keeps is kept under title_id: the player's presence ("playing"), their achievements, sessions
// and crates. A title that must stay apart from another version of the same game (a decompilation beside its
// recompilation) gives its own id here.
enum class LiveBackend { kMock, kServer };

struct LiveOptions {
  LiveBackend backend = LiveBackend::kMock;
  std::filesystem::path data_dir;  // where the backend keeps its account
  std::string gamertag;            // kMock: the account signed in (UTF-8)
  std::string server;              // kServer: "http(s)://host:port"; empty for REXLIVELESS_SERVER, else the RexLiveless server
  uint32_t title_id = 0;           // the title being played, as the server keys it
  std::string title_name;          // its name, the player's presence while they play (UTF-8)
  std::string build;               // the program's build name, sent with leaderboard scores (a server may refuse older builds)
  // The game's own Discord server, as its invite's code ("abc123" of https://discord.gg/abc123), for Join Discord on the
  // Guide's home page. One an admin set on the server for the title goes before it; with neither there is no Join Discord.
  std::string discord_invite;
  // Called from Frame once the player accepted a game invite. The native host asks about each invite the server holds
  // for the player with the Guide's "Game Invite" message (Join Game or Decline); Join Game keeps the invited session as
  // the accepted invite, then this is called, and the title reads it with sessions::GetAcceptedInvite, as a console's
  // title hears XN_LIVE_INVITE_ACCEPTED and calls XInviteGetAcceptedInfo.
  std::function<void()> invite_accepted;
};

enum class LiveStatus {
  kOff,        // no StartLive
  kSigningIn,  // started, not signed in yet (the sign-in screen may be asking)
  kSignedIn,   // signed in (the server may still be out of reach: then it keeps trying)
  kSignedOut,  // the player chose to play offline, or signed out; they can sign in later, in the Guide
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

// Whether a player (by XUID) is the signed in player's friend, as of the backend's last sync (XUserAreUsersFriends).
// Any thread. False without StartLive.
bool IsFriend(uint64_t xuid);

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

// A photo the title submits to its title server (XTS_PhotoSubmit): the title's photo record (`stats`, as the title packs
// it) and the JPEG, kept by the server under title_id. `done` is called as SendCrate's is, with the server's id for the
// photo (0 with the reason when it was not taken). The mock takes every photo, its ids counting from 1. Any thread.
// False without StartLive; done is not called then.
using PhotoSubmitted = std::function<void(bool ok, uint32_t id, const std::string& error)>;
bool SubmitPhoto(std::vector<uint8_t> stats, std::vector<uint8_t> jpeg, PhotoSubmitted done);

// A player's gamer card as the backend knows it: the player signed in, or one of their friends; none for anyone else
// (the backend has no profile of them). Any thread.
struct LiveGamercard {
  uint64_t xuid = 0;
  std::string gamertag;
  uint32_t gamerscore = 0;
  std::string motto;
  bool online = false;
  std::string status;  // presence text while online
};
std::optional<LiveGamercard> FindGamercard(uint64_t xuid);

// A message box over everything else, as the Game Invite's: a title, a body and a column of buttons, opened by a later
// Frame once no keyboard or other message box is up. For a title's system screen the native host has no Guide page for
// (a gamer card, the marketplace). `done` is called once, from a later Frame (or Shutdown), with the button pressed, or
// -1 when the player backed out. IsOpen holds while it is up. Any thread. False before Install; done is not called then.
bool ShowMessage(std::string title, std::string body, std::vector<std::string> buttons, std::function<void(int pressed)> done);

// Online play: the title's sockets and XNet (net), and its Xbox Live sessions (sessions), the same ones a recompiled
// title gets through its imports, called directly. Peers address each other as on a console: a peer's XNADDR in a
// session (XNKID) becomes an IN_ADDR the title sends to and hears from, and the datagrams go straight to it, or through
// the RexLiveless server's relay when its network can't be reached directly. Copies of a title on one PC each take a
// port slot of their own, so System Link and online play work between them too.
//
// Everything is keyed by the title_id StartLive was given, so a title with its own id (a decompilation beside its
// recompilation) never meets the other's players. Sessions need a server: with the mock, or before the player is
// signed in, searches find nothing and a hosted session is known only to this copy. Any thread; the session and QoS
// calls wait on the server (up to a few seconds each), so a title calls them off its frame.
namespace net {

// XNADDR (36 bytes), XNKID (8) and XNKEY (16), as a console lays them out.
using XnAddr = std::array<uint8_t, 36>;
using XnKid = std::array<uint8_t, 8>;
using XnKey = std::array<uint8_t, 16>;

// What tells this device from others of the same host name (every Steam Deck is "steamdeck", most phones "localhost"):
// any text that is its own and stays the same from run to run, such as a random one the app keeps in a file. Two devices
// that look the same drop each other's datagrams. Once, before any other call here and before StartLive; without it the
// host name alone counts.
void SetMachineId(std::string id);

// A title socket of the console's type (1 stream, 2 datagram; VDP is UDP underneath): its handle, or 0 (LastError).
uint32_t OpenSocket(uint32_t type);
// closesocket; false when there is no such socket.
bool CloseSocket(uint32_t socket);
// setsockopt with the console's level and option numbers (SO_BROADCAST, SO_SNDBUF, SO_RCVBUF, TCP_NODELAY; the rest
// do not apply on a PC and are taken as set). False when there is no such socket.
bool SetSocketOption(uint32_t socket, uint32_t level, uint32_t option, int value);
// ioctlsocket FIONBIO.
bool SetSocketNonBlocking(uint32_t socket, bool on);
// bind to the title's port (any address); this copy's slot moves the real port. False with LastError set.
bool BindSocket(uint32_t socket, uint16_t port);
// select on one socket: 1 readable, 0 not within timeout_ms, -1 for an error.
int SocketReadable(uint32_t socket, int timeout_ms);
// sendto: `address` is the IPv4 address as a number (a peer's IN_ADDR from XnAddrToInAddr, a broadcast, or a plain
// address). The bytes sent, or -1 with LastError set.
int SendTo(uint32_t socket, const void* data, uint32_t size, uint32_t address, uint16_t port);
// recvfrom: one datagram, and where it came from as the title addresses it (a peer by its IN_ADDR). The bytes, or -1
// with LastError set (WSAEWOULDBLOCK when there is none on a non blocking socket).
int ReceiveFrom(uint32_t socket, void* buffer, uint32_t size, uint32_t* address, uint16_t* port);
// WSAGetLastError, for the calling thread.
uint32_t LastError();

// XNetGetTitleXnAddr: this copy's XNADDR, and the XNET_GET_XNADDR flags (ethernet and static, online once signed in
// to a server). It carries the signed in account, so peers know whose address it is.
uint32_t GetTitleXnAddr(XnAddr* address);
// XNetXnAddrToInAddr and XNetInAddrToXnAddr: a peer's XNADDR in a session (kid null for none) to the IN_ADDR the
// title sends to and hears it from, and back (false for an IN_ADDR no peer has).
uint32_t XnAddrToInAddr(const XnAddr& address, const XnKid* kid);
bool InAddrToXnAddr(uint32_t in_addr, XnAddr* address, XnKid* kid);

// XNetQosLookup's answer for one session's host: contacted, what its host listens with (XNetQosListen's data, from
// the server), and the round trip and bandwidth a console would report for a good connection.
struct QosAnswer {
  bool contacted = true;
  std::vector<uint8_t> data;
  uint32_t rtt_min_ms = 30;
  uint32_t rtt_median_ms = 50;
  uint32_t up_bits_per_second = 8 * 1024 * 1024;
  uint32_t down_bits_per_second = 8 * 1024 * 1024;
};
// XNetQosLookup of the sessions' hosts, one answer each.
std::vector<QosAnswer> QosLookup(const std::vector<XnKid>& sessions);
// XNetQosListen with data: what the hosted session answers probes with, published with it.
void QosListen(const XnKid& session, std::vector<uint8_t> data);

}  // namespace net

namespace sessions {

// XSESSION_INFO: the session id (XNKID), its host's XNADDR and its key exchange key (60 bytes).
using SessionInfo = std::array<uint8_t, 60>;

// A property a session advertises (XUSER_PROPERTY): its id and XUSER_DATA type (the id's top four bits), and its
// value: a number's bits for the numeric types (an int32 or a float in the low 32), the text of a string (type 4),
// the bytes of a blob (type 6).
struct Property {
  uint32_t id = 0;
  uint8_t type = 0;
  uint64_t value = 0;
  std::u16string text;
  std::vector<uint8_t> blob;
};

// A context (XUSER_CONTEXT): its id and value.
using Context = std::pair<uint32_t, uint32_t>;

// XSessionCreate for the title's handle of a session. The host (flags bit 0, XSESSION_CREATE_HOST) makes its info (a
// new id, this copy's XNADDR, a key) and a nonce into *info and *nonce and publishes the session; a joiner gives the
// info it found in *info. The console's result (0).
uint32_t Create(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private, SessionInfo* info, uint64_t* nonce);
// XSessionModify, XSessionJoin* and XSessionLeave* (count players), XSessionDelete.
uint32_t Modify(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private);
uint32_t Join(uint32_t handle, uint32_t count);
uint32_t Leave(uint32_t handle, uint32_t count);
uint32_t Delete(uint32_t handle);

// XUserSetContext and XUserSetProperty: what the title's sessions advertise. XUserGetContext: a context's value, 0
// when it was never set.
void SetContext(uint32_t id, uint32_t value);
void SetProperty(const Property& property);
uint32_t GetContext(uint32_t id);

// A session the server lists: its info, open and filled slots, its properties and contexts (with any the search
// filtered on that its host did not set).
struct Found {
  SessionInfo info{};
  uint32_t open_public = 0, open_private = 0;
  uint32_t filled_public = 0, filled_private = 0;
  std::vector<Property> properties;
  std::vector<Context> contexts;
};

// XSessionSearch: up to max_results of the title's sessions other players host. XSessionSearchByID: one by its id,
// none once it has ended.
std::vector<Found> Search(uint32_t max_results, const std::vector<Property>& filter_properties, const std::vector<Context>& filter_contexts);
std::optional<Found> SearchById(const net::XnKid& kid);

// XInviteSend: the player's friend (by XUID) invited to the session this copy hosts, in the background. False when
// nothing is hosted or they are no friend.
bool SendInvite(uint64_t xuid);

// XInviteGetAcceptedInfo: the invite the player accepted last (who sent it and the session), if any.
struct AcceptedInvite {
  uint64_t inviter = 0;
  SessionInfo info{};
};
std::optional<AcceptedInvite> GetAcceptedInvite();

}  // namespace sessions

// Stats and leaderboards (XSessionWriteStats, XUserReadStats, XUserCreateStatsEnumeratorBy*), kept by the server per
// title (LiveOptions::title_id), one row per player per view. Which property feeds which column of a view, and how it
// adds up, is the title's SPA: a native host gives it (SetSpa) before writing or reading. Writes go to the server in
// the background; reads ask it and wait for the answer (a few seconds at most), so call them off the game's thread.
// Only the signed in player's own stats are written. Any thread.
namespace stats {

// The title's SPA: its XDBF, as the title resource of its XEX holds it (the stats views in its XVC2 table, their names
// in its string table). False when it is no XDBF with an XVC2 table.
bool SetSpa(std::vector<uint8_t> xdbf);

// An XUSER_DATA value: its type (1 int32, 2 int64, 3 double, 4 unicode, 5 float, 6 binary, 7 date time, 0xFF none), a
// number for the integer types and date times, a real for double and float, and a string's UTF-16BE bytes (with its
// terminator) or a blob's bytes, as the console keeps them.
struct Value {
  uint8_t type = 0xFF;
  int64_t number = 0;
  double real = 0.0;
  std::vector<uint8_t> data;
};

// XSESSION_VIEW_PROPERTIES: the properties written to a view.
struct Property {
  uint32_t id = 0;
  Value value;
};
struct ViewProperties {
  uint32_t view = 0;
  std::vector<Property> properties;
};

// XSessionWriteStats: a player's properties per view, mapped to the views' columns by the SPA and sent. The console's
// result: 0, or 1627 (ERROR_FUNCTION_FAILED) when scores can't be posted now.
uint32_t Write(uint64_t xuid, const std::vector<ViewProperties>& views);

// XUSER_STATS_SPEC: a view and the columns asked of it (0xFFFF rank, 0xFFFE rating, 0xFFFD gamer name, or a column of
// the view).
struct Spec {
  uint32_t view = 0;
  std::vector<uint16_t> columns;
};

// A read's view, its rows and their columns (the spec's, in its order); a column the player has no value in yet has the
// column's type and no value.
struct Column {
  uint16_t id = 0;
  Value value;
};
struct Row {
  uint64_t xuid = 0;
  uint32_t rank = 0;  // 0: not ranked
  int64_t rating = 0;
  std::string gamertag;
  std::vector<Column> columns;
};
struct View {
  uint32_t id = 0;
  uint32_t total = 0;  // the rows the view has on the server
  std::vector<Row> rows;
};

// XUserReadStats: a row per player, in the order asked, ranked or not; one view per spec.
std::vector<View> ReadPlayers(uint32_t title_id, const std::vector<uint64_t>& xuids, const std::vector<Spec>& specs);

// XUserCreateStatsEnumeratorByXuid (the rows around that player), ByRank (from that rank, 1 the top) and ByRating
// (from that rating): up to `rows` rows of each view.
enum class Pivot { kXuid, kRank, kRating };
std::vector<View> Enumerate(uint32_t title_id, Pivot by, uint64_t pivot, uint32_t rows, const std::vector<Spec>& specs);

// Whether a view's column holds a string (the gamer name, a unicode or binary column), for a results buffer's size.
bool IsStringColumn(uint32_t view, uint16_t column);

}  // namespace stats

}  // namespace rexglue_guide::native
