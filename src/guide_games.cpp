// Achievements, leaderboards and the games a player has played.

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdlib>
#include <cmath>
#include <span>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "guide_dialog.h"
#include "image.h"
#include "live_stats.h"

namespace rexglue_guide {

using namespace ui;
using assets::Sound;

void GuideDialog::AchievementsRows(std::vector<Row>& rows, Page&) {
  if (host_.TitleId().empty()) {
    rows.push_back({.label = "Achievements load with the game", .disabled = true});
    return;
  }
  std::vector<TitleAchievement> list = host_.Achievements();
  std::stable_sort(list.begin(), list.end(), [](const TitleAchievement& a, const TitleAchievement& b) { return a.unlocked > b.unlocked; });
  for (const TitleAchievement& a : list) {
    rows.push_back({.label = a.label,
                    .sub = a.unlocked || a.locked_description.empty() ? a.description : a.locked_description,
                    .detail = std::to_string(a.gamerscore) + " G",
                    .icon = AchievementIcon(a.id),
                    .icon_dim = !a.unlocked});
  }
  if (rows.empty()) rows.push_back({.label = "This game has no achievements", .disabled = true});
}

std::vector<std::pair<uint32_t, std::string>> GuideDialog::ListedLeaderboards() {
  const TitleInfo* t = backend_->title(host_.TitleId());
  auto hidden = [t](uint32_t id) {
    return t && std::find(t->hidden_boards.begin(), t->hidden_boards.end(), id) != t->hidden_boards.end();
  };
  std::vector<std::pair<uint32_t, std::string>> list;
  for (const auto& board : stats::Leaderboards()) {
    if (hidden(board.id)) continue;
    const auto named = t ? t->boards.find(board.id) : decltype(t->boards.end()){};
    list.push_back({board.id, t && named != t->boards.end() ? named->second : board.name});
  }
  // Ones only an admin named (the game left them "...").
  if (t) {
    for (const auto& [id, name] : t->boards) {
      if (std::none_of(list.begin(), list.end(), [id](const auto& b) { return b.first == id; })) list.push_back({id, name});
    }
  }
  return list;
}

void GuideDialog::LeaderboardsRows(std::vector<Row>& rows, Page&) {
  for (const auto& [id, name] : ListedLeaderboards()) {
    rows.push_back({.label = name, .activate = [this, id, name] {
                      Push({PageKind::kLeaderboard, name, std::to_string(id)});
                    }});
  }
  if (rows.empty()) rows.push_back({.label = "This game has no leaderboards", .disabled = true});
}

ImTextureID GuideDialog::GameIcon(const std::string& title_id, int64_t version, bool* loading) {
  if (loading) *loading = false;
  if (version < 0) {
    const TitleInfo* t = backend_->title(title_id);
    version = t ? t->icon : 0;
  }
  if (!version) {
    // No icon from an admin: the game's own tile from the Gamerpic Database,
    // which has its title ids in lowercase.
    std::string id = title_id;
    std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return GameGamerpicTexture(id, "8000", false, loading);
  }
  const std::string key = title_id + "_" + std::to_string(version);
  if (auto it = game_icons_.find(key); it != game_icons_.end()) return it->second;
  const std::string file = backend_->TitleIcon(title_id, version);
  if (file.empty()) {
    if (loading) *loading = true;
    return 0;  // downloading
  }
  int w = 0, h = 0;
  const std::vector<uint8_t> rgba = image::Decode(file.data(), file.size(), &w, &h);
  return game_icons_[key] = rgba.empty() ? ImTextureID(0) : textures_.Rgba("game_icon:" + key, rgba.data(), w, h);
}

namespace {

// How long a profile's games stay as read before a page showing them reads
// them again.
constexpr float kProfileRefresh = 30.0f;

std::string AchievementCount(uint32_t unlocked, uint32_t total) {
  return std::to_string(unlocked) + (total ? " of " + std::to_string(total) : "") +
         (total == 1 || (!total && unlocked == 1) ? " achievement" : " achievements");
}

}  // namespace

void GuideDialog::PlayerGamesRows(std::vector<Row>& rows, Page& page) {
  const std::string gamertag = page.arg;
  auto& f = player_games_[gamertag];
  if (!f.loading && time_ - f.at >= kProfileRefresh) {
    f.loading = true;
    backend_->PlayerGames(gamertag, [this, gamertag](const Result& r, std::vector<PlayedGame> games) {
      auto& g = player_games_[gamertag];
      g.loading = false;
      g.at = time_;
      g.error = r.ok ? "" : r.error;
      if (r.ok) g.value = std::move(games);
    });
  }
  if (f.at < -999.0f) {
    rows.push_back({.label = "Loading...", .disabled = true});
    return;
  }
  if (!f.error.empty() && f.value.empty()) {
    rows.push_back({.label = "Couldn't load the games", .sub = f.error, .disabled = true});
    return;
  }
  for (const PlayedGame& g : f.value) {
    rows.push_back({.label = g.name,
                    .sub = AchievementCount(g.achievements, g.achievements_total) + "  -  " + TimeAgo(g.last_played),
                    .detail = std::to_string(g.gamerscore) +
                              (g.gamerscore_total ? " / " + std::to_string(g.gamerscore_total) : "") + " G",
                    .lazy_icon = [this, id = g.title_id, v = g.icon](bool* loading) { return GameIcon(id, v, loading); },
                    .activate = [this, gamertag, g] {
                      Push({PageKind::kPlayerGame, g.name, gamertag + "|" + g.title_id});
                    }});
  }
  if (rows.empty()) rows.push_back({.label = "No games played yet", .disabled = true});
}

void GuideDialog::PlayerGameRows(std::vector<Row>& rows, Page& page) {
  const size_t bar = page.arg.find('|');
  const std::string gamertag = page.arg.substr(0, bar);
  const std::string title_id = bar == std::string::npos ? "" : page.arg.substr(bar + 1);
  auto& f = player_game_[page.arg];
  if (!f.loading && time_ - f.at >= kProfileRefresh) {
    f.loading = true;
    backend_->PlayerGame(gamertag, title_id, [this, key = page.arg](const Result& r, PlayedGameDetail detail) {
      auto& g = player_game_[key];
      g.loading = false;
      g.at = time_;
      g.error = r.ok ? "" : r.error;
      if (r.ok) g.value = std::move(detail);
    });
  }
  if (f.at < -999.0f) {
    rows.push_back({.label = "Loading...", .disabled = true});
    return;
  }
  if (!f.error.empty() && f.value.achievements.empty() && f.value.boards.empty()) {
    rows.push_back({.label = "Couldn't load the game", .sub = f.error, .disabled = true});
    return;
  }
  // The game running here has its achievements' pictures and descriptions;
  // others have only what the server keeps.
  const bool running = title_id == host_.TitleId();
  std::map<uint32_t, TitleAchievement> local;
  if (running) {
    for (TitleAchievement& a : host_.Achievements()) local[a.id] = std::move(a);
  }
  for (const BoardPlace& b : f.value.boards) {
    Row row{.label = b.name,
            .sub = "#" + std::to_string(b.rank) + " of " + std::to_string(b.total),
            .detail = FormatScore(std::llround(b.rating)),
            .glyph = Glyph::kPeople};
    if (running) row.activate = [this, b] { Push({PageKind::kLeaderboard, b.name, std::to_string(b.id)}); };
    rows.push_back(std::move(row));
  }
  for (const AchievementRecord& a : f.value.achievements) {
    Row row{.label = a.label, .sub = "Unlocked " + TimeAgo(a.unlocked), .detail = std::to_string(a.gamerscore) + " G"};
    if (auto it = local.find(a.id); it != local.end()) {
      row.icon = AchievementIcon(a.id);
      if (!it->second.description.empty()) row.sub = it->second.description;
    } else if (a.icon) {
      // From the server (an admin's Guide gave it the game's icons).
      row.lazy_icon = [this, title_id, id = a.id, v = a.icon](bool* loading) {
        return RemoteAchievementIcon(title_id, id, v, loading);
      };
    } else {
      row.glyph = Glyph::kTrophy;
    }
    rows.push_back(std::move(row));
  }
  if (rows.empty()) rows.push_back({.label = "Nothing unlocked or ranked yet", .disabled = true});
}

std::string GuideDialog::PlayerGameSummary(const Page& page) {
  const size_t bar = page.arg.find('|');
  if (bar == std::string::npos) return "";
  auto it = player_games_.find(page.arg.substr(0, bar));
  if (it == player_games_.end()) return "";
  for (const PlayedGame& g : it->second.value) {
    if (g.title_id != page.arg.substr(bar + 1)) continue;
    return AchievementCount(g.achievements, g.achievements_total) + "  -  " + std::to_string(g.gamerscore) +
           (g.gamerscore_total ? " of " + std::to_string(g.gamerscore_total) : "") + " G";
  }
  return "";
}

void GuideDialog::LeaderboardRows(std::vector<Row>& rows, Page& page) {
  const bool in = backend_->signed_in();
  const stats::Board board = stats::TopRows(uint32_t(std::strtoul(page.arg.c_str(), nullptr, 10)));
  if (board.loading) {
    rows.push_back({.label = "Loading...", .disabled = true});
    return;
  }
  if (board.failed) {
    rows.push_back({.label = "Couldn't reach RexLiveless", .sub = "Try again in a moment.", .disabled = true});
    return;
  }
  const uint64_t me = backend_->me().xuid;
  for (const stats::BoardRow& r : board.rows) {
    const bool mine = r.xuid == me;
    rows.push_back({.label = std::to_string(r.rank) + ".  " + r.gamertag,
                    .detail = FormatScore(r.rating),
                    .unread = mine,
                    .activate = [this, gt = r.gamertag, mine] { Push({PageKind::kGamercard, mine ? "Profile" : gt, gt}); }});
  }
  if (rows.empty()) rows.push_back({.label = "No scores yet", .sub = "Be the first on this leaderboard.", .disabled = true});
}

std::string GuideDialog::AchievementSummary() {
  int total = 0, unlocked = 0;
  for (const TitleAchievement& a : host_.Achievements()) {
    ++total;
    unlocked += a.unlocked;
  }
  return total ? std::to_string(unlocked) + " of " + std::to_string(total) : "";
}

void GuideDialog::WatchAchievements() {
  for (const TitleAchievement& a : host_.TakeUnlocks()) {
    Toast t;
    t.icon = AchievementIcon(a.id);
    if (!t.icon) t.glyph = Glyph::kTrophy;
    t.line1 = "Achievement unlocked";
    t.line2 = std::to_string(a.gamerscore) + "G - " + a.label;
    ShowToast(std::move(t));
  }
}

ImTextureID GuideDialog::AchievementIcon(uint32_t id) {
  const std::string key = host_.TitleId() + "/" + std::to_string(id);
  if (auto it = achievement_icons_.find(key); it != achievement_icons_.end()) return it->second;
  const std::string file = host_.AchievementIcon(id);
  const ImTextureID icon = file.empty() ? ImTextureID(0) : textures_.Picture("achievement:" + key, std::span(reinterpret_cast<const uint8_t*>(file.data()), file.size()));
  return achievement_icons_[key] = icon;
}

// Another player's achievement in a game the server has its icon for.
ImTextureID GuideDialog::RemoteAchievementIcon(const std::string& title_id, uint32_t id, int64_t version,
                                               bool* loading) {
  const std::string file = backend_->AchievementIconImage(title_id, id, version);
  if (loading) *loading = file.empty();
  if (file.empty()) return 0;
  const std::string key = "ach:" + title_id + "/" + std::to_string(id) + "_" + std::to_string(version);
  return textures_.Picture(key, std::span(reinterpret_cast<const uint8_t*>(file.data()), file.size()));
}

}  // namespace rexglue_guide
