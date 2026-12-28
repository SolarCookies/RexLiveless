// The Guide in a native host: see native_guide.h. Player 1's account is the one native_live.cpp signs in, which moves it
// on each frame and tells the app of it; a native title has no other players' accounts.

#include "native_guide.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "guide_dialog.h"
#include "live.h"
#include "native_live.h"
#include "native_title.h"

namespace rexglue_guide {

// System Settings > Config lists the rexglue settings registry (guide_config.cpp); a native host has none
// (GuideHost::HasSettings), and nothing to save.
void GuideDialog::ConfigRows(std::vector<Row>&, Page&) {}

void GuideDialog::FlushSettings(bool) {}

namespace native::guide {

namespace {

// Achievements unlocked, for their pop-ups; from any thread, and whether or not there is a Guide yet.
std::mutex g_unlocked_mutex;
std::vector<uint32_t> g_unlocked;

class NativeHost final : public GuideHost {
 public:
  NativeHost(Config config, Backend& account) : account_(account), guide_(std::make_unique<GuideDialog>(*this, std::move(config))) {}

  void Frame(const Input& input, float dt, ImVec2 display, ImDrawList* list) {
    input_ = &input;
    guide_->Frame(dt, display, list);
    input_ = nullptr;
  }
  GuideDialog& guide() { return *guide_; }

  Backend& Account(int) override { return account_; }
  Backend* MadeAccount(int user) const override { return user == 0 ? &account_ : nullptr; }
  bool SignsIn() const override { return true; }
  void Update(float time) override { time_ = time; }

  bool GuideKeyPressed() override { return input_->toggle; }
  NavInput Poll(float, bool, int) override { return input_->nav; }
  int PlayerOf(int) const override { return 0; }
  GuideMouse Mouse() override { return input_->mouse; }
  KeyInput Keys() override { return input_->keys; }
  // The app holds its own input while native.h IsOpen says so.
  void HoldInput(ImVec2, bool) override {}

  std::string TitleId() const override;
  std::vector<TitleAchievement> Achievements() override;
  std::string AchievementIcon(uint32_t id) override { return title::AchievementIcon(id); }
  std::vector<TitleAchievement> TakeUnlocks() override;
  // A native title asks for no page of the Guide's (native.h ShowMessage is its system screens').
  void TellSystemUi(bool) override {}
  void AcceptInvite(const Notification& invite, std::function<void(const std::string& error)> done) override { live::JoinInvite(invite.session_id, invite.from_xuid, std::move(done)); }

  bool HasSettings() const override { return false; }
  // A server of the player's own choosing is no mistake to warn of all through the game.
  bool WarnsOverGame() const override { return false; }

 private:
  void ReadUnlocked();

  Backend& account_;
  const Input* input_ = nullptr;  // during Frame
  float time_ = 0.0f;

  // What the account has unlocked: read from the server now and then, and added to as the player unlocks more.
  std::set<uint32_t> unlocked_;
  uint64_t unlocked_of_ = 0;  // the XUID they are of
  float unlocked_read_at_ = 0.0f;
  bool reading_ = false;

  std::unique_ptr<GuideDialog> guide_;
};

std::unique_ptr<NativeHost> g_host;

std::string NativeHost::TitleId() const {
  char id[9];
  std::snprintf(id, sizeof(id), "%08X", rexglue_guide::live::TitleId());
  return id;
}

void NativeHost::ReadUnlocked() {
  constexpr float kReadEvery = 30.0f;
  const uint64_t xuid = account_.me().xuid;
  const bool other = xuid != unlocked_of_;
  if (other) {
    unlocked_.clear();
    unlocked_of_ = xuid;
  }
  if (xuid == 0 || reading_ || (!other && time_ - unlocked_read_at_ < kReadEvery)) {
    return;
  }
  reading_ = true;
  unlocked_read_at_ = time_;
  account_.PlayerGame(account_.me().gamertag, TitleId(), [this, xuid](const Result& result, PlayedGameDetail detail) {
    reading_ = false;
    if (!result.ok || xuid != unlocked_of_) {
      return;
    }
    for (const AchievementRecord& record : detail.achievements) {
      unlocked_.insert(record.id);
    }
  });
}

std::vector<TitleAchievement> NativeHost::Achievements() {
  ReadUnlocked();
  std::vector<TitleAchievement> list = title::Achievements();
  for (TitleAchievement& achievement : list) {
    achievement.unlocked = unlocked_.contains(achievement.id);
  }
  return list;
}

std::vector<TitleAchievement> NativeHost::TakeUnlocks() {
  std::vector<uint32_t> ids;
  {
    std::lock_guard lock(g_unlocked_mutex);
    ids.swap(g_unlocked);
  }
  std::vector<TitleAchievement> unlocks;
  for (const uint32_t id : ids) {
    unlocked_.insert(id);
    const std::vector<TitleAchievement>& known = title::Achievements();
    const auto it = std::find_if(known.begin(), known.end(), [id](const TitleAchievement& a) { return a.id == id; });
    if (it != known.end()) {
      unlocks.push_back(*it);
      unlocks.back().unlocked = true;
    }
  }
  return unlocks;
}

}  // namespace

void Start(Config config, Backend& account) {
  g_host = std::make_unique<NativeHost>(std::move(config), account);
}

void Stop() {
  g_host.reset();
}

void Frame(const Input& input, float dt, ImVec2 display, ImDrawList* list) {
  if (g_host) {
    g_host->Frame(input, dt, display, list);
  }
}

bool IsUp() {
  return g_host && g_host->guide().open();
}

bool HoldsInput() {
  return g_host && g_host->guide().input_held();
}

void ShowSignIn() {
  if (g_host) {
    g_host->guide().ShowSignIn();
  }
}

void SignedInToast() {
  if (g_host) {
    g_host->guide().SignedInToast();
  }
}

void Notify(const Notification& notification) {
  if (g_host) {
    g_host->guide().OnNotification(notification);
  }
}

void Unlocked(uint32_t id) {
  std::lock_guard lock(g_unlocked_mutex);
  g_unlocked.push_back(id);
}

}  // namespace native::guide

}  // namespace rexglue_guide
