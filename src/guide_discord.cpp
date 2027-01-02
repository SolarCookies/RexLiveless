// The game's own Discord server: Join Discord on the home page.

#include <algorithm>
#include <string>

#include <SDL3/SDL_misc.h>

#include "guide_dialog.h"

namespace rexglue_guide {

namespace {

// An invite code as Discord makes them. Anything else, from the server or the app, is taken as none, so what the Guide
// opens is always an address on discord.gg.
bool IsInviteCode(const std::string& code) {
  const auto allowed = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; };
  return code.size() >= 2 && code.size() <= 32 && std::all_of(code.begin(), code.end(), allowed);
}

}  // namespace

std::string GuideDialog::DiscordInvite() const {
  const TitleInfo* title = backend_->title(host_.TitleId());
  if (title && IsInviteCode(title->discord_invite)) return title->discord_invite;
  return IsInviteCode(config_.discord_invite) ? config_.discord_invite : "";
}

void GuideDialog::JoinDiscord(const std::string& invite) {
  ShowMessage({"Join Discord", "Open the Discord server of " + config_.title_name + "? It opens in Discord or your browser.",
               {"Open", "Cancel"}, 0, [this, invite](int button) {
                 if (button != 0) return;
                 const std::string url = "https://discord.gg/" + invite;
                 if (OpenUrl(url)) return;
                 // No browser here, as on a console: the address to type elsewhere.
                 ShowMessage({"Join Discord", "It couldn't be opened here. On a phone or a PC, go to:\ndiscord.gg/" + invite, {"OK"}});
               }});
}

bool GuideDialog::OpenUrl(const std::string& url) const {
  return config_.open_url ? config_.open_url(url) : SDL_OpenURL(url.c_str());
}

}  // namespace rexglue_guide
