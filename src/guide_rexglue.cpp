// The Guide in a rexglue program: a dialog of the runtime's UI system, reading
// its pads, settings and achievements. The accounts it signs in are what the
// XAM overrides answer the title with (xam_live.cpp).

#include <rexglue_guide/guide.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <rex/filesystem/xdbf.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/logger.h>
#include <rex/platform/file.h>
#include <rex/ppc/image.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>
#include <rex/title.h>
#include <rex/ui/ui_system.h>
#include <rex/utility.h>
#include <rex/xam/achievement_manager.h>

#include "audio.h"
#include "guest.h"
#include "guide_dialog.h"
#include "guide_host.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "live.h"
#include "live_sessions.h"
#include "live_stats.h"
#include "log.h"

namespace rexglue_guide {

namespace {

// The Guide's settings, scope "guide".
class GuideSettings final : public rex::SettingOwner {
 public:
  GuideSettings() : rex::SettingOwner("guide") {}
  REX_SETTING(std::string, bind, "F10", "Open the Guide", rex::kKeyChord);
};

GuideSettings& Settings() {
  static GuideSettings* settings = new GuideSettings();
  return *settings;
}

// A key chord's text ("F10", "Ctrl+Shift+G") as an ImGui key and its modifiers.
struct Chord {
  ImGuiKey key = ImGuiKey_None;
  bool ctrl = false, shift = false, alt = false;
};

bool SameText(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

Chord ParseChord(std::string_view text) {
  Chord chord;
  while (!text.empty()) {
    const size_t plus = text.find('+', 1);
    const std::string_view part = text.substr(0, plus);
    text = plus == std::string_view::npos ? std::string_view() : text.substr(plus + 1);
    if (SameText(part, "ctrl") || SameText(part, "control")) {
      chord.ctrl = true;
    } else if (SameText(part, "shift")) {
      chord.shift = true;
    } else if (SameText(part, "alt")) {
      chord.alt = true;
    } else {
      chord.key = ImGuiKey_None;
      for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        if (SameText(part, ImGui::GetKeyName(ImGuiKey(k)))) {
          chord.key = ImGuiKey(k);
          break;
        }
      }
      if (chord.key == ImGuiKey_None) return {};
    }
  }
  return chord;
}

// The guide.bind chord was pressed this frame.
bool BoundKeyPressed() {
  const ImGuiIO& io = ImGui::GetIO();
  static std::string parsed_text;
  static Chord chord;
  const std::string text = Settings().bind.Get();
  if (text != parsed_text) {
    parsed_text = text;
    chord = ParseChord(text);
  }
  return chord.key != ImGuiKey_None && ImGui::IsKeyPressed(chord.key, false) && io.KeyCtrl == chord.ctrl &&
         io.KeyShift == chord.shift && io.KeyAlt == chord.alt;
}

// A metadata file where the runtime looks for one: only in title.metadata_root when it's set,
// otherwise in <game>/metadata, <game>/../metadata, then <game>.
std::optional<std::filesystem::path> FindMetadataPath(rex::kernel::TitleRuntime& runtime,
                                                      const std::filesystem::path& relative) {
  rex::kernel::TitlePaths& paths = runtime.GetTitlePaths();
  std::vector<std::filesystem::path> roots;
  if (paths.metadata_root.GetLayer() != rex::SettingLayer::kDefault) {
    roots.push_back(paths.metadata_root.Get());
  } else {
    const std::filesystem::path game = paths.game_root.Get();
    roots = {game / "metadata", game.parent_path() / "metadata", game};
  }
  for (const auto& root : roots) {
    std::error_code ec;
    const std::filesystem::path path = root / relative;
    if (std::filesystem::is_regular_file(path, ec)) return path;
  }
  return std::nullopt;
}

// An achievement's icon file where the runtime looks for it: its own metadata path, icons/<image
// id>.png in the metadata, then the title's XDBF image. Empty if none.
std::string AchievementIconFile(rex::kernel::TitleRuntime& runtime, const rex::Achievement& info) {
  auto metadata = [&runtime](const std::filesystem::path& relative) -> std::string {
    if (relative.empty()) return {};
    if (const auto path = FindMetadataPath(runtime, relative)) {
      if (std::ifstream file(*path, std::ios::binary); file) {
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      }
    }
    if (const auto embedded = rex::ppc::FindEmbeddedMetadataAsset(relative)) {
      return std::string(reinterpret_cast<const char*>(embedded->bytes.data()), embedded->bytes.size());
    }
    return {};
  };
  std::string file = metadata(info.icon_path);
  if (file.empty() && info.image_id) file = metadata(std::filesystem::path("icons") / (std::to_string(info.image_id) + ".png"));
  if (file.empty() && info.image_id) {
    const auto xdbf = runtime.GetTitleXDBF();
    if (xdbf && xdbf->IsValid()) {
      if (const auto block = xdbf->GetEntry(rex::filesystem::XDBFSection::kImage, info.image_id)) {
        file.assign(reinterpret_cast<const char*>(block.buffer), block.size);
      }
    }
  }
  return file;
}

TitleAchievement Described(const rex::Achievement& a, bool unlocked) {
  return {.id = a.id, .gamerscore = a.gamerscore, .label = a.label, .description = a.description, .locked_description = a.unachieved_description, .unlocked = unlocked};
}

// The runtime's side of the Guide, and the dialog the UI system draws.
class RexglueHost final : public GuideHost, public rex::ui::DialogBase {
 public:
  RexglueHost(rex::ui::IUISystem& ui, Config config);
  ~RexglueHost() override;

  bool Draw(ImGuiIO& io) override;
  GuideDialog& guide() { return *guide_; }

  Backend& Account(int user) override;
  Backend* MadeAccount(int user) const override { return accounts_[user].get(); }
  bool SignsIn() const override { return false; }
  void Update(float time) override;

  bool GuideKeyPressed() override { return BoundKeyPressed(); }
  NavInput Poll(float dt, bool text_entry, int controller) override { return input_.Poll(dt, text_entry, controller); }
  int PlayerOf(int controller) const override;
  bool LettersBound() const override { return Input::KeyboardPlayer() >= 0; }
  GuideMouse Mouse() override;
  KeyInput Keys() override { return KeyInputFromImGui(); }
  void HoldInput(ImVec2 display, bool typing) override;

  std::string TitleId() const override;
  std::vector<TitleAchievement> Achievements() override;
  std::string AchievementIcon(uint32_t id) override;
  std::vector<TitleAchievement> TakeUnlocks() override;
  void TellSystemUi(bool shown) override { guest::Broadcast(kNotifySystemUi, shown ? 1 : 0); }
  void AcceptInvite(const Notification& invite, std::function<void(const std::string& error)> done) override;

  bool HasSettings() const override { return true; }

 private:
  void ReportTitle(float time);
  void UploadAchievementIcons(Backend& backend, const std::string& title_id);
  // Drops the callback: removed while its title is loaded, otherwise left (its manager is gone).
  void DropAchievementListener();

  std::filesystem::path data_dir_;
  std::string title_name_;
  std::function<int(int controller)> player_for_controller_;
  Input input_;
  // Each player's account (players 2-4 made when their controller first opens
  // the Guide).
  std::unique_ptr<Backend> accounts_[live::kMaxUsers];
  bool was_signed_in_[live::kMaxUsers] = {};
  float last_report_ = -100.0f;
  std::string icons_checked_;  // the title UploadAchievementIcons has looked at

  // The title's achievement callback and the runtime it was registered with. The unlocks it
  // queues outlive the Guide, as the callback can outlive it.
  struct Unlocks {
    std::mutex mutex;
    std::vector<rex::xam::AchievementEvent> events;
  };
  rex::ScopeGuard achievement_listener_;
  const void* achievement_runtime_ = nullptr;
  std::shared_ptr<Unlocks> unlocks_ = std::make_shared<Unlocks>();

  std::unique_ptr<GuideDialog> guide_;
};

RexglueHost* g_host = nullptr;
rex::ScopeGuard g_dialog_guard;  // removes it from the UI system

// Config::leaderboard_block, for the game's threads (set once, at Install), and
// when the player was last told a score wasn't posted (steady-clock seconds).
std::function<std::string()> g_leaderboard_block;
std::atomic<int64_t> g_leaderboard_told{INT64_MIN};
// Config::build, set once at Install.
std::string g_build;
constexpr int64_t kLeaderboardTellEvery = 30;

RexglueHost::RexglueHost(rex::ui::IUISystem& ui, Config config) {
  // REXGLUE_GUIDE_DATA lets a second copy on the same PC use another account.
  if (const char* dir = std::getenv("REXGLUE_GUIDE_DATA"); dir && *dir) config.data_dir = dir;
  if (config.data_dir.empty()) config.data_dir = rex::platform::GetExecutableFolder() / "guide";
  if (config.title_name.empty()) config.title_name = "This Game";
  data_dir_ = config.data_dir;
  title_name_ = config.title_name;
  player_for_controller_ = config.player_for_controller;
  input_.SetUiThread(&ui);
  guide_ = std::make_unique<GuideDialog>(*this, std::move(config));
}

RexglueHost::~RexglueHost() {
  guide_.reset();
  for (int user = 0; user < live::kMaxUsers; ++user) live::Attach(user, nullptr);
  DropAchievementListener();
}

bool RexglueHost::Draw(ImGuiIO& io) {
  // Draws in the UI system's context, then hands back whichever was current.
  struct ContextScope {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit ContextScope(ImGuiContext* ctx) { ImGui::SetCurrentContext(ctx); }
    ~ContextScope() { ImGui::SetCurrentContext(previous); }
  } context_scope(io.Ctx);
  guide_->Frame(io.DeltaTime, io.DisplaySize, ImGui::GetForegroundDrawList());
  return true;
}

// Player 1's account lives in the data folder itself (as before there were
// players); 2-4's in player2..4 below it, so each remembers its own.
Backend& RexglueHost::Account(int user) {
  if (!accounts_[user]) {
    const std::filesystem::path dir = user == 0 ? data_dir_ : data_dir_ / ("player" + std::to_string(user + 1));
    const char* mock = std::getenv("REXLIVELESS_MOCK");
    accounts_[user] = mock && *mock == '1' ? CreateMockBackend(dir) : CreateServerBackend(dir);
    accounts_[user]->on_notification = [this](const Notification& n) { guide_->OnNotification(n); };
    live::Attach(user, accounts_[user].get());
  }
  return *accounts_[user];
}

void RexglueHost::Update(float time) {
  bool signin_changed = false;
  for (int user = 0; user < live::kMaxUsers; ++user) {
    Backend* b = accounts_[user].get();
    if (!b) continue;
    b->Update(time);
    if (b->signed_in() != was_signed_in_[user]) {
      was_signed_in_[user] = b->signed_in();
      signin_changed = true;
    }
  }
  live::Pump();
  if (signin_changed) live::NotifySigninChanged();
  ReportTitle(time);
}

int RexglueHost::PlayerOf(int controller) const {
  if (controller == kGuideFromSdl) return 0;
  if (controller == kGuideFromKeyboard) return std::max(0, Input::KeyboardPlayer());
  const int player = player_for_controller_ ? player_for_controller_(controller) : controller;
  return player >= 0 && player < live::kMaxUsers ? player : -1;
}

GuideMouse RexglueHost::Mouse() {
  const ImGuiIO& io = ImGui::GetIO();
  GuideMouse mouse;
  mouse.valid = ImGui::IsMousePosValid();
  mouse.pos = io.MousePos;
  mouse.delta = io.MouseDelta;
  mouse.wheel = io.MouseWheel;
  mouse.down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
  mouse.clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  mouse.right_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
  mouse.any_down = ImGui::IsAnyMouseDown();
  return mouse;
}

// An invisible window over everything keeps the mouse from the windows under it.
void RexglueHost::HoldInput(ImVec2 display, bool typing) {
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(display);
  ImGui::SetNextWindowFocus();
  ImGui::Begin("##rexglue_guide", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav);
  ImGui::End();
  // Typing on the physical keyboard: the drawer only turns the window's text
  // input on (SDL's, without which typed characters never arrive, while keys
  // like Backspace do) for an ImGui text field, which the Guide's keyboard
  // isn't. So tell ImGui one wants text this frame; it's off again once the
  // keyboard closes.
  if (typing) ImGui::GetCurrentContext()->PlatformImeData.WantTextInput = true;
}

std::string RexglueHost::TitleId() const {
  auto* runtime = REX_RUNTIME();
  if (!runtime) return "";
  char title_id[9];
  std::snprintf(title_id, sizeof(title_id), "%08X", runtime->GetTitleID());
  return title_id;
}

std::vector<TitleAchievement> RexglueHost::Achievements() {
  std::vector<TitleAchievement> list;
  auto* runtime = REX_RUNTIME();
  if (!runtime) return list;
  auto& manager = runtime->GetAchievementManager();
  for (const auto& a : manager.ListAchievements()) list.push_back(Described(a, manager.IsUnlocked(a.id)));
  return list;
}

std::string RexglueHost::AchievementIcon(uint32_t id) {
  auto* runtime = REX_RUNTIME();
  if (!runtime) return "";
  for (const auto& a : runtime->GetAchievementManager().ListAchievements()) {
    if (a.id == id) return AchievementIconFile(*runtime, a);
  }
  return "";
}

// Unlocks arrive on the game's threads.
std::vector<TitleAchievement> RexglueHost::TakeUnlocks() {
  std::vector<TitleAchievement> unlocked;
  auto* runtime = REX_RUNTIME();
  // A title loaded or unloaded since: the callback belongs to the one loaded now.
  if (runtime != achievement_runtime_) DropAchievementListener();
  if (achievement_runtime_) {
    std::vector<rex::xam::AchievementEvent> events;
    {
      std::lock_guard lock(unlocks_->mutex);
      events.swap(unlocks_->events);
    }
    for (const auto& e : events) unlocked.push_back(Described(e.achievement, true));
    return unlocked;
  }
  if (!runtime) return unlocked;
  achievement_listener_ = runtime->GetAchievementManager().RegisterNotificationCallback(
      [unlocks = unlocks_](const rex::xam::AchievementEvent& e) {
        std::lock_guard lock(unlocks->mutex);
        unlocks->events.push_back(e);
      });
  achievement_runtime_ = runtime;
  return unlocked;
}

void RexglueHost::DropAchievementListener() {
  if (!achievement_runtime_) return;
  if (REX_RUNTIME() == achievement_runtime_) {
    achievement_listener_.Reset();
  } else {
    // Its title has unloaded with the manager the guard would remove it from.
    (void)new rex::ScopeGuard(std::move(achievement_listener_));
  }
  achievement_runtime_ = nullptr;
}

void RexglueHost::AcceptInvite(const Notification& invite, std::function<void(const std::string& error)> done) {
  std::string error;
  const bool ok = !invite.session_id.empty() && sessions::AcceptInvite(invite.session_id, invite.from_xuid, &error);
  done(ok ? std::string() : error.empty() ? "That game has ended." : error);
}

// Presence and unlocked achievements for the server, every few seconds.
void RexglueHost::ReportTitle(float time) {
  if (time - last_report_ < 5.0f) return;
  last_report_ = time;
  auto* runtime = REX_RUNTIME();
  if (!runtime) return;
  const std::string title_id = TitleId();
  // Every player is playing; achievements are player 1's (the runtime's
  // profile).
  for (auto& b : accounts_) {
    if (b) b->SetTitle(title_id, title_name_);
  }
  Backend* player1 = accounts_[0].get();
  if (!player1->signed_in() || !player1->connected()) return;
  sessions::RefreshFriendSessions();
  auto& manager = runtime->GetAchievementManager();
  // The game's name, achievement totals and named leaderboards, for profiles
  // and the server's list of games (sent once a session).
  uint32_t achievements_total = 0, gamerscore_total = 0;
  for (const auto& a : manager.ListAchievements()) {
    ++achievements_total;
    gamerscore_total += a.gamerscore;
  }
  std::map<uint32_t, std::string> boards;
  for (const auto& b : stats::Leaderboards()) boards[b.id] = b.name;
  player1->ReportTitleInfo(title_id, title_name_, achievements_total, gamerscore_total, boards);
  UploadAchievementIcons(*player1, title_id);
  std::vector<AchievementRecord> unlocked;
  for (const auto& a : manager.ListAchievements()) {
    if (!manager.IsUnlocked(a.id)) continue;
    // FILETIME (100 ns since 1601) to unix seconds.
    const uint64_t ft = manager.GetUnlockTime(a.id).value_or(0);
    const int64_t unix_time = ft ? int64_t(ft / 10000000ULL) - 11644473600LL : int64_t(std::time(nullptr));
    unlocked.push_back({a.id, a.gamerscore, a.label, unix_time});
  }
  player1->ReportAchievements(title_id, unlocked);
}

// An admin's Guide gives the server the running game's achievement icons it
// hasn't got, so profiles show them to anyone (once a session).
void RexglueHost::UploadAchievementIcons(Backend& backend, const std::string& title_id) {
  if (!backend.is_admin() || icons_checked_ == title_id) return;
  icons_checked_ = title_id;
  backend.AchievementIconIds(title_id, [this, &backend, title_id](const Result& r, std::vector<uint32_t> have) {
    auto* runtime = REX_RUNTIME();
    if (!r.ok || !runtime) {
      icons_checked_.clear();  // again on a later report
      return;
    }
    int sent = 0;
    for (const auto& a : runtime->GetAchievementManager().ListAchievements()) {
      if (std::find(have.begin(), have.end(), a.id) != have.end()) continue;
      std::string file = AchievementIconFile(*runtime, a);
      if (file.empty()) continue;
      backend.UploadAchievementIcon(title_id, a.id, std::move(file), nullptr);
      ++sent;
    }
    if (sent) RG_INFO("Rexglue Guide: uploading {} achievement icon(s) for {}", sent, title_id);
  });
}

}  // namespace

rex::Result<void> Configure(rex::SettingsRegistry& settings) {
  REX_TRY_VOID(settings.Register(Settings()));
  settings.AddAlias("bind_guide", "guide.bind");
  return rex::GetLogger().AddCategories(rex::log::kGuideLog);
}

void ConfigureFonts(ImFontAtlas* atlas) {
  ui::ConfigureFonts(atlas);
}

void Install(rex::ui::IUISystem& ui, Config config) {
  if (g_host) return;
  g_leaderboard_block = config.leaderboard_block;
  g_build = config.build;
  g_host = new RexglueHost(ui, std::move(config));
  g_dialog_guard = ui.AddDialog(*g_host);
}

void Shutdown() {
  if (g_host) {
    g_dialog_guard.Reset();
    delete g_host;
    g_host = nullptr;
  }
  audio::Shutdown();
}

bool ShowTitleKeyboard(KeyboardRequest request) {
  if (!g_host) return false;
  g_host->guide().RequestKeyboard(std::move(request));
  return true;
}

bool IsOpen() {
  return g_host && g_host->guide().input_held();
}

bool SignedIn(int user) {
  return live::Snapshot(user).signed_in;
}

void live::RequestGamercard(uint64_t xuid) {
  if (g_host) g_host->guide().RequestGamercard(xuid);
}

void live::RequestSignIn() {
  if (g_host) g_host->guide().RequestSignIn();
}

const std::string& live::Build() {
  return g_build;
}

std::string live::LeaderboardBlockReason() {
  return g_leaderboard_block ? g_leaderboard_block() : std::string();
}

std::string live::LeaderboardBlocked() {
  std::string why = LeaderboardBlockReason();
  if (why.empty()) return why;
  const int64_t now =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t told = g_leaderboard_told.load();
  if ((told == INT64_MIN || now - told >= kLeaderboardTellEvery) && g_leaderboard_told.compare_exchange_strong(told, now)) {
    live::Post([why](Backend& b) {
      if (b.on_notification) b.on_notification({.text = "Not posted to the leaderboard: " + why + "."});
    });
  }
  return why;
}

}  // namespace rexglue_guide
