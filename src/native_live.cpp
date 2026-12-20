// The native host's Live (native.h): a backend signed in on the frame clock, the friends asked for answered once it
// has them, the player's achievements reported, and the title's crates sent and collected through the server's crate
// API (the recompiled Guide carries them over the title server instead, XTS).
//
// A server account comes from data_dir when one is remembered. Otherwise the on-screen keyboard asks for a gamertag,
// then a password: the backend signs in with them, and a gamertag nobody has yet becomes a new account.

#include "native_live.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "backend.h"
#include "http.h"
#include "live.h"
#include "live_sessions.h"
#include "log.h"
#include "rexglue_guide/native.h"

namespace rexglue_guide::native {

namespace live {

namespace {

using json = nlohmann::json;

// Seconds signed in without the server's first answer (unreachable, say) before the friends are given as they are.
constexpr double kFriendsWait = 10.0;
constexpr const char* kSignInTitle = "Sign in to RexLiveless";
constexpr size_t kGamertagLength = 15;
constexpr size_t kPasswordLength = 64;

struct State {
  std::unique_ptr<Backend> backend;
  // Held to make or drop the backend, and by live::Snapshot, which the game's threads call (the networking).
  std::mutex backend_mutex;
  std::atomic<uint32_t> title_id{0};
  LiveOptions options;
  std::string title;  // options.title_id as the server writes it, 8 hex digits
  std::atomic<LiveStatus> status{LiveStatus::kOff};
  double clock = 0.0;
  double signed_in_at = -1.0;
  std::string gamertag;  // the sign in keyboard's

  // Filled from any thread, emptied by Update.
  std::mutex mutex;
  std::deque<FriendsDone> friends_waiting;
  std::deque<std::function<void()>> answers;  // answers ready without the server, given by the next Update
  std::vector<AchievementRecord> achievements;
  LivePlayer player;

  std::unique_ptr<http::Worker> worker;  // crate and photo calls
  std::atomic<uint32_t> mock_photos{0};  // the mock's photo ids, from 1

  std::set<uint64_t> invites_asked;  // the game invites (notification ids) the player was asked about this run
};

State& Get() {
  static State state;
  return state;
}

std::string Hex(const uint8_t* bytes, size_t size) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string text;
  text.reserve(size * 2);
  for (size_t i = 0; i < size; ++i) {
    text += kDigits[bytes[i] >> 4];
    text += kDigits[bytes[i] & 15];
  }
  return text;
}

std::vector<uint8_t> Unhex(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(std::strtoul(text.substr(i, 2).c_str(), nullptr, 16)));
  }
  return bytes;
}

std::string XuidText(uint64_t xuid) {
  char text[17];
  std::snprintf(text, sizeof(text), "%016llX", static_cast<unsigned long long>(xuid));
  return text;
}

uint64_t XuidOf(const json& value) {
  return value.is_string() ? std::strtoull(value.get<std::string>().c_str(), nullptr, 16) : 0;
}

// The server's reason for an error answer, or what went wrong on the way.
std::string ErrorOf(const http::Response& r) {
  if (r.status == 0) {
    return r.error.empty() ? "Can't reach the RexLiveless server." : r.error;
  }
  try {
    return json::parse(r.body).value("error", "The RexLiveless server had a problem.");
  } catch (...) {
    return "The RexLiveless server had a problem (" + std::to_string(r.status) + ").";
  }
}

bool IsServer(const State& state) {
  return state.options.backend == LiveBackend::kServer;
}

// An answer given by the next Update, as the server's answers are.
void AnswerLater(State& state, std::function<void()> answer) {
  std::lock_guard lock(state.mutex);
  state.answers.push_back(std::move(answer));
}

// A call to the server's API as the player signed in; false (nothing sent) while nobody is.
bool Post(State& state, const std::string& path, const json& body, http::Worker::Done done) {
  const LiveSnapshot snapshot = state.backend->Snapshot();
  if (!snapshot.signed_in || snapshot.token.empty() || !state.worker) {
    return false;
  }
  const http::Endpoint endpoint{snapshot.server_host, snapshot.server_port, snapshot.server_tls};
  state.worker->Post(endpoint, "POST", path, body.dump(), snapshot.token, std::move(done));
  return true;
}

void AskGamertag(State& state, const std::string& note);

// Signs in with what the keyboard was given; a gamertag nobody has becomes a new account. A failure asks again.
void SignInWith(State& state, const std::string& gamertag, const std::string& password) {
  RG_INFO("RexLiveless: signing in as {}", gamertag);
  state.backend->SignIn(gamertag, password, [&state, gamertag, password](const Result& login) {
    if (login.ok) {
      RG_INFO("RexLiveless: signed in as {}", gamertag);
      return;
    }
    state.backend->CreateAccount(gamertag, password, 0, [&state, gamertag, login](const Result& created) {
      if (created.ok) {
        RG_INFO("RexLiveless: made the account {}", gamertag);
        return;
      }
      // The gamertag is someone's (the server answers so when it is taken): the password was wrong.
      const bool taken = created.error.find("taken") != std::string::npos;
      AskGamertag(state, taken ? login.error : created.error);
    });
  });
}

void AskPassword(State& state) {
  TextInput request;
  request.title = kSignInTitle;
  request.description = "The password of " + state.gamertag + ". For a new account, the password it gets (at least 6 characters).";
  request.masked = true;
  request.max_length = kPasswordLength;
  ShowKeyboard(std::move(request), [&state](std::optional<std::string> password) {
    if (!password) {
      AskGamertag(state, {});
      return;
    }
    SignInWith(state, state.gamertag, *password);
  });
}

// The sign in keyboard: the gamertag first, with why the last try failed.
void AskGamertag(State& state, const std::string& note) {
  state.status = LiveStatus::kSigningIn;
  TextInput request;
  request.title = kSignInTitle;
  request.description = note.empty() ? "Your RexLiveless gamertag. One nobody has yet makes a new account." : note;
  request.text = state.gamertag;
  request.max_length = kGamertagLength;
  ShowKeyboard(std::move(request), [&state](std::optional<std::string> gamertag) {
    if (!gamertag) {
      RG_INFO("RexLiveless: the sign in was cancelled");
      state.status = LiveStatus::kSignedOut;
      return;
    }
    state.gamertag = *gamertag;
    if (const std::string problem = ValidateGamertag(state.gamertag); !problem.empty()) {
      AskGamertag(state, problem);
      return;
    }
    AskPassword(state);
  });
}

std::vector<LiveFriend> FriendsOf(const Backend& backend) {
  std::vector<LiveFriend> friends;
  for (const Friend& from : backend.friends()) {
    const uint32_t title = from.online ? static_cast<uint32_t>(std::strtoul(from.title_id.c_str(), nullptr, 16)) : 0;
    friends.push_back({from.profile.xuid, from.profile.gamertag, from.online, from.online ? from.status : std::string(), title});
  }
  return friends;
}

// Whether the backend has the friends: signed in and, with a server, its first answer come (or long enough without).
bool FriendsReady(const State& state) {
  return state.backend->connected() || state.clock - state.signed_in_at >= kFriendsWait;
}

}  // namespace

// The player's answer to a game invite (PromptInvites). Join Game fetches the invited session and keeps it as the
// accepted invite (sessions::StoreAcceptedInvite, which waits on the server, so off the drawing thread); once it is
// kept the invite is dropped and the app told (LiveOptions::invite_accepted), as the Guide closes and tells the title.
// A session that cannot be joined says why, the invite left as it is. Decline drops the invite; backed out of, it is
// only marked read.
void AnswerInvite(uint64_t id, const std::string& session, uint64_t inviter, int pressed) {
  State& state = Get();
  if (!state.backend) {
    return;
  }
  if (pressed == 1) {
    state.backend->Dismiss(id);
    return;
  }
  if (pressed != 0) {
    state.backend->MarkRead(id);
    return;
  }
  std::thread([id, session, inviter] {
    std::string error;
    const bool ok = !session.empty() && rexglue_guide::sessions::StoreAcceptedInvite(session, inviter, &error);
    State& state = Get();
    std::lock_guard lock(state.mutex);
    state.answers.push_back([id, ok, error] {
      State& state = Get();
      if (!ok) {
        ShowMessage({.title = "Game Invite", .body = error.empty() ? "That game has ended." : error, .buttons = {"OK"}});
        return;
      }
      if (state.backend) {
        state.backend->Dismiss(id);
      }
      RG_INFO("RexLiveless: a game invite was accepted");
      if (state.options.invite_accepted) {
        state.options.invite_accepted();
      }
    });
  }).detach();
}

// Each game invite the server holds for the player, asked about once, with the Guide's message (guide_friends.cpp
// OpenNotification): "<who> invited you to their garden.", Join Game or Decline.
void PromptInvites(State& state) {
  for (const Notification& n : state.backend->notifications()) {
    if (n.kind != NotificationKind::kInvite || !n.unread || !state.invites_asked.insert(n.id).second) {
      continue;
    }
    MessageRequest request;
    request.title = "Game Invite";
    request.body = n.from + " " + n.text + ".";
    request.buttons = {"Join Game", "Decline"};
    request.done = [id = n.id, session = n.session_id, inviter = n.from_xuid](int pressed) { AnswerInvite(id, session, inviter, pressed); };
    ShowMessage(std::move(request));
  }
}

void Update(float dt) {
  State& state = Get();
  if (!state.backend) {
    return;
  }
  state.clock += dt;
  state.backend->Update(state.clock);
  if (state.worker) {
    state.worker->Pump();
  }
  std::deque<std::function<void()>> answers;
  {
    std::lock_guard lock(state.mutex);
    answers.swap(state.answers);
  }
  for (std::function<void()>& answer : answers) {
    answer();
  }

  const bool signed_in = state.backend->signed_in();
  if (signed_in) {
    state.status = LiveStatus::kSignedIn;
  } else if (state.status == LiveStatus::kSignedIn) {
    // Signed out by the server (the remembered account is no longer valid): asked again.
    state.signed_in_at = -1.0;
    AskGamertag(state, "Please sign in again.");
  }
  {
    std::lock_guard lock(state.mutex);
    state.player = signed_in ? LivePlayer{state.backend->me().xuid, state.backend->me().gamertag} : LivePlayer{};
  }
  if (!signed_in) {
    return;
  }
  if (state.signed_in_at < 0.0) {
    state.signed_in_at = state.clock;
  }
  PromptInvites(state);
  if (!FriendsReady(state)) {
    return;
  }
  std::deque<FriendsDone> waiting;
  std::vector<AchievementRecord> achievements;
  {
    std::lock_guard lock(state.mutex);
    waiting.swap(state.friends_waiting);
    achievements = state.achievements;
  }
  for (FriendsDone& done : waiting) {
    done(FriendsOf(*state.backend));
  }
  // The backend sends each one once, when connected.
  if (!achievements.empty()) {
    state.backend->ReportAchievements(state.title, achievements);
  }
}

void Stop() {
  State& state = Get();
  std::deque<FriendsDone> friends;
  std::deque<std::function<void()>> answers;
  {
    std::lock_guard lock(state.mutex);
    friends.swap(state.friends_waiting);
    answers.swap(state.answers);
    state.achievements.clear();
    state.player = {};
  }
  for (FriendsDone& done : friends) {
    done({});
  }
  for (std::function<void()>& answer : answers) {
    answer();
  }
  // Crate calls still on their way are dropped with the worker: their done is never called.
  state.worker.reset();
  {
    std::lock_guard lock(state.backend_mutex);
    state.backend.reset();
  }
  state.status = LiveStatus::kOff;
}

}  // namespace live

void StartLive(LiveOptions options) {
  live::State& state = live::Get();
  if (!live::HostInstalled() || state.backend) {
    return;
  }
  char title[9];
  std::snprintf(title, sizeof(title), "%08X", options.title_id);
  state.title = title;
  state.options = std::move(options);
  state.clock = 0.0;
  state.signed_in_at = -1.0;
  state.gamertag = state.options.gamertag;
  state.status = LiveStatus::kSigningIn;
  state.title_id = state.options.title_id;
  std::lock_guard backend_lock(state.backend_mutex);
  if (live::IsServer(state)) {
    state.backend = CreateServerBackend(state.options.data_dir, state.options.server);
    state.worker = std::make_unique<http::Worker>();
    state.backend->SetTitle(state.title, state.options.title_name);
    RG_INFO("RexLiveless: Live through {} as title {}", state.backend->server_name(), state.title);
    if (state.backend->remembered_gamertag().empty()) {
      live::AskGamertag(state, {});
    } else {
      state.backend->SignInRemembered([](const Result& r) {
        if (!r.ok) {
          RG_WARN("RexLiveless: the remembered account didn't sign in: {}", r.error);
        }
      });
    }
    return;
  }
  // The mock takes any password; its account is remembered in data_dir.
  state.backend = CreateMockBackend(state.options.data_dir);
  state.backend->SetTitle(state.title, state.options.title_name);
  state.backend->SignIn(state.options.gamertag, "native", [](const Result&) {});
}

bool LiveStarted() {
  return live::HostInstalled() && live::Get().status != LiveStatus::kOff;
}

LiveStatus GetLiveStatus() {
  return live::HostInstalled() ? live::Get().status.load() : LiveStatus::kOff;
}

LivePlayer GetLivePlayer() {
  live::State& state = live::Get();
  std::lock_guard lock(state.mutex);
  return state.player;
}

bool ReadFriends(FriendsDone done) {
  if (!LiveStarted()) {
    return false;
  }
  live::State& state = live::Get();
  std::lock_guard lock(state.mutex);
  state.friends_waiting.push_back(std::move(done));
  return true;
}

void ReportAchievements(const std::vector<LiveAchievement>& unlocked) {
  if (!LiveStarted()) {
    return;
  }
  live::State& state = live::Get();
  std::lock_guard lock(state.mutex);
  for (const LiveAchievement& a : unlocked) {
    const auto known = std::find_if(state.achievements.begin(), state.achievements.end(), [&](const AchievementRecord& r) { return r.id == a.id; });
    if (known == state.achievements.end()) {
      state.achievements.push_back({.id = a.id, .gamerscore = a.gamerscore, .label = a.label, .unlocked = a.unlocked});
    }
  }
}

bool SendCrate(uint64_t to, const std::string& description, std::vector<uint8_t> data, CrateSent done) {
  if (!LiveStarted()) {
    return false;
  }
  live::State& state = live::Get();
  if (!live::IsServer(state)) {
    live::AnswerLater(state, [done = std::move(done)] { done(true, {}); });
    return true;
  }
  const live::json body = {{"title_id", state.title}, {"to", live::XuidText(to)}, {"description", description}, {"data", live::Hex(data.data(), data.size())}};
  const bool sent = live::Post(state, "/api/crates", body, [done](const http::Response& r) {
    if (r.status != 200) {
      RG_WARN("RexLiveless: a crate wasn't sent: {}", live::ErrorOf(r));
    }
    done(r.status == 200, r.status == 200 ? std::string() : live::ErrorOf(r));
  });
  if (!sent) {
    live::AnswerLater(state, [done = std::move(done)] { done(false, "Not signed in to RexLiveless."); });
  }
  return true;
}

bool ReceiveCrates(uint32_t max, CratesReceived done) {
  if (!LiveStarted()) {
    return false;
  }
  live::State& state = live::Get();
  if (!live::IsServer(state)) {
    live::AnswerLater(state, [done = std::move(done)] { done(true, {}, 0); });
    return true;
  }
  const bool sent = live::Post(state, "/api/crates/retrieve", {{"title_id", state.title}, {"max", max}}, [done](const http::Response& r) {
    if (r.status != 200) {
      RG_WARN("RexLiveless: the crates couldn't be collected: {}", live::ErrorOf(r));
      return done(false, {}, 0);
    }
    std::vector<LiveCrate> crates;
    uint32_t remaining = 0;
    try {
      const live::json j = live::json::parse(r.body);
      for (const live::json& c : j.value("crates", live::json::array())) {
        crates.push_back({live::XuidOf(c.value("from_xuid", live::json())), c.value("from", ""), live::XuidOf(c.value("to_xuid", live::json())), c.value("description", ""), live::Unhex(c.value("data", ""))});
      }
      remaining = j.value("remaining", 0u);
    } catch (...) {
      RG_WARN("RexLiveless: the server's crates couldn't be read");
      return done(false, {}, 0);
    }
    done(true, std::move(crates), remaining);
  });
  if (!sent) {
    live::AnswerLater(state, [done = std::move(done)] { done(false, {}, 0); });
  }
  return true;
}

bool SubmitPhoto(std::vector<uint8_t> stats, std::vector<uint8_t> jpeg, PhotoSubmitted done) {
  if (!LiveStarted()) {
    return false;
  }
  live::State& state = live::Get();
  if (!live::IsServer(state)) {
    const uint32_t id = ++state.mock_photos;
    live::AnswerLater(state, [done = std::move(done), id] { done(true, id, {}); });
    return true;
  }
  const live::json body = {{"title_id", state.title}, {"stats", live::Hex(stats.data(), stats.size())}, {"data", live::Hex(jpeg.data(), jpeg.size())}};
  const bool sent = live::Post(state, "/api/title_photos", body, [done](const http::Response& r) {
    if (r.status != 200) {
      RG_WARN("RexLiveless: a photo wasn't submitted: {}", live::ErrorOf(r));
      return done(false, 0, live::ErrorOf(r));
    }
    uint32_t id = 0;
    try {
      id = live::json::parse(r.body).value("id", 0u);
    } catch (...) {
      RG_WARN("RexLiveless: the server's answer to a photo couldn't be read");
    }
    done(id != 0, id, id != 0 ? std::string() : "The RexLiveless server had a problem.");
  });
  if (!sent) {
    live::AnswerLater(state, [done = std::move(done)] { done(false, 0, "Not signed in to RexLiveless."); });
  }
  return true;
}

std::optional<LiveGamercard> FindGamercard(uint64_t xuid) {
  const LiveSnapshot s = rexglue_guide::live::Snapshot();
  if (!s.signed_in || xuid == 0) {
    return std::nullopt;
  }
  if (s.me.xuid == xuid) {
    return LiveGamercard{.xuid = xuid, .gamertag = s.me.gamertag, .gamerscore = s.me.gamerscore, .motto = s.me.motto, .online = true};
  }
  for (const Friend& f : s.friends) {
    if (f.profile.xuid == xuid) {
      return LiveGamercard{.xuid = xuid, .gamertag = f.profile.gamertag, .gamerscore = f.profile.gamerscore, .motto = f.profile.motto, .online = f.online, .status = f.status};
    }
  }
  return std::nullopt;
}

}  // namespace rexglue_guide::native

// The live state the networking, sessions and stats read (live.h), in a native host: player 1 is the account StartLive
// signed in; there are no others.
namespace rexglue_guide::live {

LiveSnapshot Snapshot(int user) {
  native::live::State& state = native::live::Get();
  std::lock_guard lock(state.backend_mutex);
  if (user != 0 || !state.backend) {
    return {};
  }
  return state.backend->Snapshot();
}

bool Online() {
  const LiveSnapshot s = Snapshot();
  return s.signed_in && s.connected;
}

uint32_t TitleId() {
  return native::live::Get().title_id;
}

// The build name StartLive was given (LiveOptions::build), sent with leaderboard scores.
const std::string& Build() {
  return native::live::Get().options.build;
}

}  // namespace rexglue_guide::live
