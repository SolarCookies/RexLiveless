// The native host's Live (native.h): a backend signed in on the frame clock, the friends asked for answered once it
// has them, the player's achievements reported, and the title's crates sent and collected through the server's crate
// API (the recompiled Guide carries them over the title server instead, XTS).
//
// A server account comes from data_dir when one is remembered. Otherwise the Guide's sign-in screen opens
// (native_guide.h): the player makes an account, signs in to one, or closes it to play offline.

#include "native_live.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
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
#include "native_guide.h"
#include "rexglue_guide/native.h"

namespace rexglue_guide::native {

namespace live {

namespace {

using json = nlohmann::json;

// Seconds signed in without the server's first answer (unreachable, say) before the friends are given as they are.
constexpr double kFriendsWait = 10.0;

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
  bool signing_in = false;  // with the account remembered (or the mock's), its answer not here yet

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

// The answer to a sign in with the account remembered: the player is told, or asked on the sign-in screen.
void RememberedSignIn(const Result& result) {
  Get().signing_in = false;
  if (result.ok) {
    guide::SignedInToast();
    return;
  }
  RG_WARN("RexLiveless: the remembered account didn't sign in: {}", result.error);
  guide::ShowSignIn();
}

// The status from what the backend and the Guide say. Signed out by the server, the player is asked to sign in again;
// signed out in the Guide, they chose to be, as when they leave the sign-in screen without an account.
void FollowSignIn(State& state) {
  if (state.backend->signed_in()) {
    if (state.status != LiveStatus::kSignedIn) {
      RG_INFO("RexLiveless: signed in as {}", state.backend->me().gamertag);
    }
    state.status = LiveStatus::kSignedIn;
  } else if (state.status == LiveStatus::kSignedIn && !guide::IsUp()) {
    state.status = LiveStatus::kSigningIn;
    guide::ShowSignIn();
  } else if (state.status == LiveStatus::kSignedIn || (state.status == LiveStatus::kSigningIn && !state.signing_in && !guide::IsUp())) {
    RG_INFO("RexLiveless: the player isn't signed in: they play offline");
    state.status = LiveStatus::kSignedOut;
  }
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

// sessions::StoreAcceptedInvite waits on the server, so it runs off the drawing thread.
void JoinInvite(const std::string& session, uint64_t inviter, std::function<void(const std::string& error)> done) {
  std::thread([session, inviter, done = std::move(done)] {
    std::string error;
    const bool ok = !session.empty() && rexglue_guide::sessions::StoreAcceptedInvite(session, inviter, &error);
    AnswerLater(Get(), [ok, error, done] {
      if (!ok) {
        done(error.empty() ? "That game has ended." : error);
        return;
      }
      RG_INFO("RexLiveless: a game invite was accepted");
      if (const State& state = Get(); state.options.invite_accepted) {
        state.options.invite_accepted();
      }
      done({});
    });
  }).detach();
}

// The player's answer to a game invite (PromptInvites). Join Game drops it once its session can be joined; one that
// can't says why, the invite left as it is. Decline drops the invite; backed out of, it is only marked read.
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
  JoinInvite(session, inviter, [id](const std::string& error) {
    if (!error.empty()) {
      ShowMessage({.title = "Game Invite", .body = error, .buttons = {"OK"}});
    } else if (Backend* const backend = Get().backend.get()) {
      backend->Dismiss(id);
    }
  });
}

// Each game invite the server holds for the player, asked about once, with the Guide's message (guide_friends.cpp
// OpenNotification): "<who> invited you to their garden.", Join Game or Decline. While the Guide is up its own pop-up
// and Notifications page show them, and one still unread is asked about once it closes.
void PromptInvites(State& state) {
  if (guide::HoldsInput()) {
    return;
  }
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

  FollowSignIn(state);
  const bool signed_in = state.backend->signed_in();
  {
    std::lock_guard lock(state.mutex);
    state.player = signed_in ? LivePlayer{state.backend->me().xuid, state.backend->me().gamertag} : LivePlayer{};
  }
  if (!signed_in) {
    state.signed_in_at = -1.0;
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
  guide::Stop();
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
  state.signing_in = false;
  state.status = LiveStatus::kSigningIn;
  state.title_id = state.options.title_id;
  const bool server = live::IsServer(state);
  {
    std::lock_guard lock(state.backend_mutex);
    state.backend = server ? CreateServerBackend(state.options.data_dir, state.options.server) : CreateMockBackend(state.options.data_dir);
  }
  state.backend->SetTitle(state.title, state.options.title_name);
  // An invite is asked about with a message box (PromptInvites), so it pops up only while the Guide is in its way.
  state.backend->on_notification = [](const Notification& n) {
    if (n.kind != NotificationKind::kInvite || guide::HoldsInput()) {
      guide::Notify(n);
    }
  };
  Config config = live::GuideConfig();
  config.title_name = state.options.title_name;
  config.data_dir = state.options.data_dir;
  config.discord_invite = state.options.discord_invite;
  guide::Start(std::move(config), *state.backend);

  if (!server) {
    // The mock takes any password; its account is remembered in data_dir.
    state.signing_in = true;
    state.backend->SignIn(state.options.gamertag, "native", live::RememberedSignIn);
    return;
  }
  state.worker = std::make_unique<http::Worker>();
  RG_INFO("RexLiveless: Live through {} as title {}", state.backend->server_name(), state.title);
  if (state.backend->remembered_gamertag().empty()) {
    guide::ShowSignIn();
    return;
  }
  state.signing_in = true;
  state.backend->SignInRemembered(live::RememberedSignIn);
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
  constexpr int64_t kJustUnlocked = 60;  // seconds: older ones are the title's whole list, with no pop-ups
  if (!LiveStarted()) {
    return;
  }
  live::State& state = live::Get();
  std::lock_guard lock(state.mutex);
  for (const LiveAchievement& a : unlocked) {
    if (std::time(nullptr) - a.unlocked < kJustUnlocked) {
      guide::Unlocked(a.id);
    }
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
