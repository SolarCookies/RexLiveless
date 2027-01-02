// The Guide: the dialog's frame, opening and closing, page stacks. What puts it
// in a program is guide_rexglue.cpp or, natively, native_guide.cpp.

#include <rexglue_guide/guide.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "audio.h"
#include "guide_dialog.h"
#include "imgui.h"
#include "live.h"

namespace rexglue_guide {

using namespace ui;
using assets::Sound;

std::mutex g_credits_mutex;

std::vector<Credit>& AppCredits() {
  static std::vector<Credit> credits;
  return credits;
}

GuideDialog::GuideDialog(GuideHost& host, Config config)
    : host_(host),
      config_(std::move(config)),
      textures_(config_.create_texture, config_.destroy_texture) {
  if (config_.title_name.empty()) config_.title_name = "This Game";
  LoadPreferences();
  LayoutBlades();
  backend_ = &host_.Account(0);
  textures_.server_gamerpic = [this](int gamerpic) { return backend_->ServerGamerpic(gamerpic); };
}

GuideDialog::~GuideDialog() {
  FlushSettings(true);
  // No title waits on a keyboard that's gone.
  keyboard_.Cancel();
  std::lock_guard lock(title_keyboards_mutex_);
  for (KeyboardRequest& r : title_keyboards_) {
    if (r.done) r.done(std::nullopt);
  }
  title_keyboards_.clear();
}

void GuideDialog::RequestKeyboard(KeyboardRequest request) {
  std::lock_guard lock(title_keyboards_mutex_);
  title_keyboards_.push_back(std::move(request));
}

void GuideDialog::PumpTitleKeyboards() {
  if (keyboard_.active() || external_keyboard_open_) return;
  KeyboardRequest next;
  {
    std::lock_guard lock(title_keyboards_mutex_);
    if (title_keyboards_.empty()) return;
    next = std::move(title_keyboards_.front());
    title_keyboards_.pop_front();
  }
  keyboard_.Open(std::move(next));
}

void GuideDialog::Frame(float dt, ImVec2 display, ImDrawList* dl) {
  dt = std::min(dt, 0.1f);
  frame_dt_ = dt;
  time_ += dt;
  display_ = display;
  mouse_ = host_.Mouse();
  SetScale(std::clamp(std::min(display_.y / 1080.0f, display_.x / 1920.0f), 0.5f, 4.0f));
  host_.Update(time_);
  WatchAchievements();
  PumpExternalKeyboard();
  PumpPhotoPicks();
  PumpDiscord();
  PumpThemeImagePicks();
  FollowSelectedTheme();
  PumpMenus();
  // A designer left some other way than Back (a page stack reset) has nothing
  // to show for.
  if (draft_ && !DesignerOpen()) draft_.reset();
  ApplyShownTheme();
  FlushSettings();

  const bool toggle = host_.GuideKeyPressed();
  const NavInput in = host_.Poll(dt, keyboard_.active(), screen_ == Screen::kClosed ? -1 : controller_);
  pad_ = in.pad_used;
  Startup();

  // The app's keyboard is up for the Guide: it has the screen and the input.
  if (external_keyboard_open_) {
    window_holds_input_ = false;
    DrawServerWarning(dl);
    DrawToasts(dl, dt);
    return;
  }

  // The on-screen keyboard has the input, over the Guide when that's up (its
  // own text entry) or over the game (the title's).
  PumpTitleKeyboards();
  if (keyboard_.active()) {
    window_holds_input_ = false;
    host_.HoldInput(display_, true);
    if (screen_ != Screen::kClosed) {
      Draw(dl);
    } else {
      // Over the game: blurred and darkened behind it, as the Guide is.
      blurred_ = DrawBlurredGame(dl, 1.0f);
      dl->AddRectFilled(ImVec2(0, 0), display_, WithAlpha(color::kBackdrop, blurred_ ? 0.65f : 1.0f));
    }
    keyboard_.Update(in, host_.Keys(), display_, dt);
    // The theme's picture across its top, as on the open blade.
    keyboard_.Draw(dl, textures_, display_, screen_ != Screen::kClosed,
                   [this](ImDrawList* list, ImVec2 p0, ImVec2 p1) { DrawThemeBackground(list, p0, p1, 0.0f, 1.0f); });
    if (!keyboard_.active()) drain_ = true;  // until the closing press is let go
    DrawServerWarning(dl);
    DrawToasts(dl, dt);
    textures_.EndFrame();
    return;
  }

  if (toggle) {
    // The keyboard's Guide key: player 1's.
    if (screen_ != Screen::kClosed && !closing_) Close();
    else if (screen_ == Screen::kClosed) OpenFor(0, -1);
  } else if (in.guide_from >= 0) {
    const int player = host_.PlayerOf(in.guide_from);
    if (player < 0) {
      // A controller that's no player: nothing to open.
    } else if (screen_ == Screen::kClosed) {
      OpenFor(player, in.guide_from);
    } else if (!closing_ && player == user_) {
      Close();
    } else if (!closing_ && !busy_ && !keyboard_.active()) {
      OpenFor(player, in.guide_from);  // another player's Guide button: theirs now
    }
  }
  if (const uint64_t xuid = gamercard_request_.exchange(0)) ShowTitleGamercard(xuid);
  if (signin_request_.exchange(false)) ShowTitleSignIn();

  if (screen_ != Screen::kClosed) {
    open_t_ = closing_ ? std::max(0.0f, open_t_ - dt / 0.14f) : std::min(1.0f, open_t_ + dt / 0.18f);
    if (closing_ && open_t_ <= 0.0f) {
      screen_ = Screen::kClosed;
      closing_ = false;
      drain_ = true;
      if (std::exchange(title_ui_, false)) host_.TellSystemUi(false);
    }
  }
  if (screen_ != Screen::kClosed) {
    window_holds_input_ = false;
    host_.HoldInput(display_, false);
    if (!closing_) HandleInput(in, dt);
    Draw(dl);
  } else {
    if (drain_ && !in.pad_held && !mouse_.any_down) drain_ = false;
    // Detached menus show over the game, under the toasts.
    DrawMenuWindows(dl, drain_ ? NavInput{} : in, dt);
  }
  DrawServerWarning(dl);
  DrawToasts(dl, dt);
  textures_.EndFrame();
}

void GuideDialog::Startup() {
  if (started_) return;
  if (time_ < 1.0f || display_.x <= 0) return;
  if (config_.ready_for_sign_in && !config_.ready_for_sign_in()) return;
  started_ = true;
  if (host_.SignsIn()) return;
  // Player 1, from any controller.
  user_ = 0;
  controller_ = -1;
  backend_ = &host_.Account(0);
  if (!backend_->remembered_gamertag().empty()) {
    backend_->SignInRemembered([this](const Result& r) {
      if (r.ok) SignedInToast();
      else OpenSignIn();
    });
  } else if (!config_.sign_in_at_startup || config_.sign_in_at_startup()) {
    OpenSignIn();
  }
}

void GuideDialog::OpenFor(int user, int controller) {
  user_ = user;
  controller_ = controller;
  backend_ = &host_.Account(user);
  message_.reset();
  if (backend_->signed_in()) {
    OpenGuide();
  } else {
    OpenSignIn();
  }
}

std::string GuideDialog::PlayerLabel() const {
  return user_ == 0 ? std::string() : "Player " + std::to_string(user_ + 1);
}

void GuideDialog::OpenGuide() {
  screen_ = Screen::kGuide;
  closing_ = false;
  open_t_ = 0.0f;
  if (draft_) {
    // Closed mid-design: back where they were.
    blade_ = BladeOf(kSettingsBlade);
  } else {
    LayoutBlades();  // with any menus added since
    ResetStacks();
    blade_ = BladeOf(kHomeBlade);
  }
  slide_ = 0.0f;
  audio::Play(Sound::kOpen);
}

void GuideDialog::OpenSignIn() {
  screen_ = Screen::kSignIn;
  closing_ = false;
  open_t_ = 0.0f;
  signin_stack_ = {Page{PageKind::kSignInHome, user_ == 0 ? "Sign In" : "Sign In - " + PlayerLabel()}};
  audio::Play(Sound::kOpen);
}

void GuideDialog::Close() {
  if (screen_ == Screen::kClosed) return;
  closing_ = true;
  audio::Play(Sound::kClose);
}

void GuideDialog::LayoutBlades() {
  std::vector<BladeSlot> left, right;
  for (const auto& menu : AppMenus()) {
    if (menu->place == MenuPlace::kLeftBlade) left.insert(left.begin(), {.menu = menu->id});
    if (menu->place == MenuPlace::kRightBlade) right.push_back({.menu = menu->id});
  }
  blades_ = std::move(left);
  for (int b = 0; b < kBladeCount; ++b) blades_.push_back({.builtin = b});
  blades_.insert(blades_.end(), right.begin(), right.end());
  stacks_.resize(blades_.size());
  for (size_t b = 0; b < stacks_.size(); ++b) {
    if (stacks_[b].empty()) stacks_[b] = {RootPage(int(b))};
  }
  blade_ = std::clamp(blade_, 0, int(blades_.size()) - 1);
}

int GuideDialog::BladeOf(int builtin) const {
  for (size_t b = 0; b < blades_.size(); ++b) {
    if (blades_[b].builtin == builtin) return int(b);
  }
  return 0;
}

Page GuideDialog::RootPage(int blade) const {
  const BladeSlot& slot = blades_[size_t(blade)];
  if (!slot.menu.empty()) {
    const auto menu = FindAppMenu(slot.menu);
    return {PageKind::kMenu, menu ? menu->title : "", slot.menu};
  }
  switch (slot.builtin) {
    case kSocialBlade: return {PageKind::kSocial, "Social"};
    case kGamesBlade: return {PageKind::kGames, "Games & Apps"};
    case kSettingsBlade: return {PageKind::kSettings, "Settings"};
    default: return {PageKind::kHome, ""};
  }
}

void GuideDialog::ResetStacks() {
  for (size_t b = 0; b < stacks_.size(); ++b) stacks_[b] = {RootPage(int(b))};
}

void GuideDialog::Push(Page page) {
  Stack().push_back(std::move(page));
  slide_ = 1.0f;
}

void GuideDialog::Pop() {
  if (Current().kind == PageKind::kThemeDesigner && !LeaveDesigner([this] { Pop(); })) return;
  if (Stack().size() > 1) {
    Stack().pop_back();
    slide_ = -1.0f;
    audio::Play(Sound::kBack);
    // Backed out of choosing a gamerpic for a profile already made.
    if (Stack().size() == 1) FinishSignUp();
  } else if (screen_ == Screen::kGuide) {
    Close();
  } else {
    Close();  // leaving the sign-in screen plays offline
  }
}

void GuideDialog::SwitchBlade(int delta) {
  const int next = std::clamp(blade_ + delta, 0, int(blades_.size()) - 1);
  if (next == blade_) return;
  blade_ = next;
  // The settings blade keeps a theme being designed.
  if (!(draft_ && blade_ == BladeOf(kSettingsBlade))) stacks_[size_t(blade_)] = {RootPage(blade_)};
  slide_ = float(delta);
  audio::Play(delta < 0 ? Sound::kPageLeft : Sound::kPageRight);
}

void AddCredit(std::string who, std::string what) {
  std::lock_guard lock(g_credits_mutex);
  AppCredits().push_back({std::move(who), std::move(what)});
}

}  // namespace rexglue_guide
