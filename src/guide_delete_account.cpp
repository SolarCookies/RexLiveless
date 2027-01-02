// Profile > Delete Account: asking for the account to be deleted, and taking that back. An admin of the server does it.

#include <ctime>
#include <optional>
#include <string>
#include <vector>

#include "guide_dialog.h"

namespace rexglue_guide {

namespace {

constexpr float kRefresh = 15.0f;
// What the server's privacy page promises.
constexpr int64_t kDeletedWithin = 30 * 24 * 60 * 60;

std::string DateOf(int64_t time) {
  const std::time_t t = std::time_t(time);
  const std::tm* local = std::localtime(&t);
  char month[32] = "";
  if (!local || !std::strftime(month, sizeof(month), "%B", local)) return "";
  return std::string(month) + " " + std::to_string(local->tm_mday) + ", " + std::to_string(local->tm_year + 1900);
}

}  // namespace

// Comes in once the server has answered, and not at all from an older one.
void GuideDialog::DeleteAccountRow(std::vector<Row>& rows) {
  const std::string gamertag = backend_->me().gamertag;
  auto& deletion = deletion_requested_[gamertag];
  if (!deletion.loading && time_ - deletion.at >= kRefresh) {
    deletion.loading = true;
    backend_->DeletionRequested([this, gamertag](const Result& r, int64_t requested) {
      auto& answered = deletion_requested_[gamertag];
      answered.loading = false;
      answered.at = time_;
      if (r.ok) answered.value = requested;
    });
  }
  if (!deletion.value) return;
  const int64_t requested = *deletion.value;
  if (requested) rows.push_back({.label = "Keep My Account", .sub = "To be deleted by " + DateOf(requested + kDeletedWithin), .activate = [this, requested] { KeepAccount(requested); }});
  else rows.push_back({.label = "Delete Account", .activate = [this] { AskToDeleteAccount(); }});
}

void GuideDialog::AskToDeleteAccount() {
  ShowMessage({"Delete Account",
               "Ask for " + backend_->me().gamertag + " to be deleted? An admin does it within 30 days. Until then you can keep playing, or change your mind here.\n\n"
               "Your friends, messages, achievements, scores and online saves go with it, for good. Saves on this device stay.",
               {"Cancel", "Ask to Delete"}, 0, [this](int button) {
                 if (button == 1) RequestDeletion(true);
               }});
}

void GuideDialog::KeepAccount(int64_t requested) {
  ShowMessage({"Keep My Account", "You asked for " + backend_->me().gamertag + " to be deleted on " + DateOf(requested) + ". Keep it after all?",
               {"Keep It", "Cancel"}, 0, [this](int button) {
                 if (button == 0) RequestDeletion(false);
               }});
}

void GuideDialog::RequestDeletion(bool ask) {
  Busy(ask ? "Asking..." : "Keeping your account...");
  backend_->RequestDeletion(ask, [this, ask, gamertag = backend_->me().gamertag](const Result& r, int64_t requested) {
    busy_.reset();
    if (!r.ok) return ShowMessage({ask ? "Delete Account" : "Keep My Account", r.error, {"OK"}});
    auto& deletion = deletion_requested_[gamertag];
    deletion.value = requested;
    deletion.at = time_;
    ShowToast({.glyph = ui::Glyph::kCheck, .line1 = ask ? "Deletion requested" : "Your account stays", .line2 = gamertag});
  });
}

}  // namespace rexglue_guide
