// The player's own Discord account: linking it to their gamertag, signing in with it, and a new password through it.
//
// The server does the talking to Discord (its src/discord_sign_in.ts). The Guide starts a flow there, opens its address in
// the player's browser, and finishes it with the code the browser gets once they have approved. On a PC the browser brings
// the code by itself (discord_listener.h). On a phone or a console the player types it.

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "discord_listener.h"
#include "guide_dialog.h"

namespace rexglue_guide {

using namespace ui;

// One of them under way. The box that waits for the player holds it, so it ends with the box.
struct GuideDialog::DiscordFlow {
  DiscordPurpose purpose;
  Backend* backend;  // whose it is: another player may have the Guide by the time the server answers
  std::unique_ptr<DiscordListener> listener;  // null when the code is typed
  DiscordStart start;
  bool opened = false;  // the browser did, on this device
  std::chrono::steady_clock::time_point ends;
};

namespace {

const char* TitleOf(DiscordPurpose purpose) {
  switch (purpose) {
    case DiscordPurpose::kLink: return "Link Discord";
    case DiscordPurpose::kSignIn: return "Sign In With Discord";
    default: return "Forgot Password";
  }
}

// The browser opens on this device, and can reach the Guide from it. A phone may stop a game that isn't on screen.
bool BrowserReachesGuide() {
  const std::string_view platform = ThisPlatform();
  return platform == "windows" || platform == "linux" || platform == "macos";
}

// An address as people type it.
std::string Typed(const std::string& address) {
  const size_t scheme = address.find("://");
  return scheme == std::string::npos ? address : address.substr(scheme + 3);
}

}  // namespace

void GuideDialog::LinkDiscord() {
  ShowMessage({"Link Discord",
               "With Discord linked you can sign in with it, and get back in if you forget your password.\n\n"
               "RexLiveless keeps your Discord account's ID number, when it was made and when you linked it. Other players don't see any of it. "
               "Unlinking deletes it.\n\nMore at " + Typed(backend_->discord().privacy),
               {"Continue", "Cancel"}, 0, [this](int button) {
                 if (button == 0) StartDiscord(DiscordPurpose::kLink);
               }});
}

void GuideDialog::UnlinkDiscord() {
  ShowMessage({"Unlink Discord",
               "Be sure you know your password: without Discord you need it to sign in, and it can't be reset.\n\n"
               "Your other devices will be signed out.",
               {"Unlink", "Cancel"}, 0, [this](int button) {
                 if (button != 0) return;
                 Busy("Unlinking Discord...");
                 backend_->UnlinkDiscord([this](const Result& r) {
                   busy_.reset();
                   if (r.ok) ShowToast({.glyph = Glyph::kCheck, .line1 = "Discord unlinked", .line2 = backend_->me().gamertag});
                   else ShowMessage({"Unlink Discord", r.error, {"OK"}});
                 });
               }});
}

void GuideDialog::StartDiscord(DiscordPurpose purpose) {
  StartDiscord(purpose, BrowserReachesGuide());
}

// `listen`: for the browser on this device to bring the code; otherwise the player types it.
void GuideDialog::StartDiscord(DiscordPurpose purpose, bool listen) {
  const auto flow = std::make_shared<DiscordFlow>();
  flow->purpose = purpose;
  flow->backend = backend_;
  if (listen) flow->listener = std::make_unique<DiscordListener>();
  if (flow->listener && !flow->listener->port()) flow->listener.reset();
  Busy("Contacting RexLiveless...");
  backend_->StartDiscord(purpose, flow->listener ? flow->listener->port() : uint16_t(0), [this, flow](const Result& r, DiscordStart start) {
    busy_.reset();
    if (backend_ != flow->backend || screen_ == Screen::kClosed) return;
    if (!r.ok) return ShowMessage({TitleOf(flow->purpose), r.error, {"OK"}});
    flow->start = std::move(start);
    flow->ends = std::chrono::steady_clock::now() + std::chrono::seconds(flow->start.seconds);
    // Whatever the server says, nothing but Discord is opened.
    flow->opened = flow->start.url.starts_with("https://discord.com/") && OpenUrl(flow->start.url);
    // No browser here to bring the code.
    if (!flow->opened && flow->listener) return StartDiscord(flow->purpose, false);
    WaitForDiscord(flow);
  });
}

void GuideDialog::WaitForDiscord(const std::shared_ptr<DiscordFlow>& flow) {
  discord_waiting_ = flow;
  const std::string title = TitleOf(flow->purpose);
  if (flow->listener) {
    ShowMessage({title, "Approve RexLiveless in your browser. The Guide carries on by itself once you have.", {"Cancel", "Type a Code Instead"}, 0, [this, flow](int button) {
                   if (button == 1) StartDiscord(flow->purpose, false);
                 }});
    return;
  }
  const std::string where = flow->opened ? "Approve RexLiveless in your browser." : "On a phone or a PC, go to:\n" + Typed(flow->start.address) + "\n\nApprove RexLiveless there.";
  ShowMessage({title, where + " It then shows a code to type here.", {"Type the Code", "Cancel"}, 0, [this, flow](int button) {
                 if (button == 0) TypeDiscordCode(flow);
               }});
}

void GuideDialog::TypeDiscordCode(const std::shared_ptr<DiscordFlow>& flow) {
  OpenKeyboard({TitleOf(flow->purpose), "Enter the code your browser shows.", "", false, 9, [this, flow](std::optional<std::string> code) {
                  if (!code) return WaitForDiscord(flow);
                  Busy("Checking the code...");
                  FinishDiscord(flow, *code);
                }});
}

void GuideDialog::PumpDiscord() {
  const std::shared_ptr<DiscordFlow> flow = discord_waiting_.lock();
  if (!flow || busy_) return;
  if (screen_ == Screen::kClosed) {
    message_.reset();  // and the flow with it
    return;
  }
  if (!flow->listener) return;
  if (const std::optional<std::string> code = flow->listener->Poll()) {
    Busy("Finishing...");
    FinishDiscord(flow, *code);
  } else if (std::chrono::steady_clock::now() >= flow->ends) {
    ShowMessage({TitleOf(flow->purpose), "That took too long. Start again when you're ready.", {"OK"}});
  }
}

void GuideDialog::FinishDiscord(const std::shared_ptr<DiscordFlow>& flow, const std::string& code) {
  flow->backend->FinishDiscord(flow->purpose, flow->start.flow, code, [this, flow, code](const DiscordAnswer& answer) {
    busy_.reset();
    if (backend_ != flow->backend) return;
    if (!answer.ok && answer.goes_on) {
      // From the browser, the box is still up, and the right answer may be on its way.
      if (!flow->listener) ShowMessage({TitleOf(flow->purpose), answer.error, {"OK"}, 0, [this, flow](int) { WaitForDiscord(flow); }});
      return;
    }
    message_.reset();
    if (!answer.ok) return ShowMessage({TitleOf(flow->purpose), answer.error, {"OK"}});
    switch (flow->purpose) {
      case DiscordPurpose::kLink: return ShowToast({.glyph = Glyph::kCheck, .line1 = "Discord linked", .line2 = answer.name});
      case DiscordPurpose::kSignIn: return SignInDone({});
      case DiscordPurpose::kReset: return AskNewPassword(flow, code, answer.name);
    }
  });
}

void GuideDialog::AskNewPassword(const std::shared_ptr<DiscordFlow>& flow, const std::string& code, const std::string& gamertag) {
  OpenKeyboard({"New Password", "Choose a new password for " + gamertag + ". At least 6 characters.", "", true, 64, [this, flow, code, gamertag](std::optional<std::string> password) {
                  if (!password) return;
                  Busy("Changing your password...");
                  flow->backend->ResetPassword(flow->start.flow, code, *password, [this, flow, code, gamertag](const DiscordAnswer& answer) {
                    if (backend_ != flow->backend) return busy_.reset();
                    if (answer.ok) return SignInDone({});
                    busy_.reset();
                    ShowMessage({"New Password", answer.error, {"OK"}, 0, [this, flow, code, gamertag, again = answer.goes_on](int) {
                                   if (again) AskNewPassword(flow, code, gamertag);
                                 }});
                  });
                }});
}

}  // namespace rexglue_guide
