// Xbox LIVE stats and leaderboards, backed by RexLiveless: the core both
// modes share (live_stats.h). It holds the title's schema, maps properties to
// columns, and writes and reads the server; the guest's structures are
// live_stats_xam.cpp's, a native host's native_stats.cpp's.

#include "live_stats.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.h"
#include "live.h"
#include "log.h"

using json = nlohmann::json;

namespace rexglue_guide::stats {
namespace {

// ------------------------------------------------------------ SPA (XVC2) --

struct Field {
  uint32_t property;
  uint16_t attr;
  uint16_t aggregation;
};

std::mutex g_schema_mutex;
std::map<uint32_t, std::vector<Field>> g_schema;  // view id -> columns
std::vector<Leaderboard> g_named;                 // views with a display name

uint16_t Load16(const uint8_t* p) {
  return uint16_t((p[0] << 8) | p[1]);
}

uint32_t Load32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

std::optional<std::vector<Field>> ViewColumns(uint32_t view_id) {
  EnsureSchema();
  std::lock_guard lock(g_schema_mutex);
  const auto it = g_schema.find(view_id);
  if (it == g_schema.end()) return std::nullopt;
  return it->second;
}

// XVC2 aggregation codes seen so far; anything else keeps the last value
// written (the best one, for the rating), and is logged once.
const char* Aggregation(const Field& f) {
  switch (f.aggregation) {
    case 0x8001: return "last";
    case 0x8009: return "min";  // lower is better: Lollipop Chainsaw's clear times
    case 0x800B: return "max";
  }
  static std::once_flag logged;
  std::call_once(logged, [&] {
    RG_WARN("RexLiveless: unknown stats aggregation {:04X} (property {:08X})", f.aggregation, f.property);
  });
  return f.attr == kColumnRating ? "max" : "last";
}

// ---------------------------------------------------------------- server --

std::string Hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789ABCDEF";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

std::vector<uint8_t> Unhex(const std::string& s) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(uint8_t(std::stoul(s.substr(i, 2), nullptr, 16)));
  return out;
}

std::string HexId(uint64_t v, int digits) {
  char t[17];
  std::snprintf(t, sizeof(t), "%0*llX", digits, static_cast<unsigned long long>(v));
  return t;
}

http::Response Api(const std::string& path, const json& body) {
  const LiveSnapshot s = live::Snapshot();
  if (!s.signed_in || s.token.empty()) return {};
  http::Endpoint endpoint{s.server_host, s.server_port, s.server_tls};
  return http::Request(endpoint, "POST", path, body.dump(), s.token, "application/json", 5000);
}

// The views of a read, in the order asked for; empty on failure.
json Read(json query) {
  const auto r = Api("/api/leaderboards/read", query);
  if (r.status != 200) {
    RG_WARN("RexLiveless: couldn't read leaderboards ({} {})", r.status, r.error);
    return json::array();
  }
  try {
    return json::parse(r.body).value("views", json::array());
  } catch (...) {
    return json::array();
  }
}

// --------------------------------------------------------------- writing --

// A property's value as a server column value: {type, value} or {type, data}.
json ValueJson(const Value& value) {
  json out = {{"type", value.type}, {"value", 0}, {"data", ""}};
  switch (value.type) {
    case kTypeInt32: out["value"] = int32_t(value.number); break;
    case kTypeInt64:
    case kTypeDateTime: out["value"] = value.number; break;
    case kTypeDouble:
    case kTypeFloat: out["value"] = value.real; break;
    case kTypeUnicode:
    case kTypeBinary: out["data"] = Hex(value.data.data(), std::min<size_t>(value.data.size(), 1024)); break;
  }
  return out;
}

// --------------------------------------------------------------- reading --

std::vector<uint8_t> Utf16Be(const std::string& text) {
  std::vector<uint8_t> bytes;
  for (char c : text) bytes.insert(bytes.end(), {0, uint8_t(c)});
  bytes.insert(bytes.end(), {0, 0});
  return bytes;
}

// One column of a server row: the rank, the gamer name, or a value (empty, of
// the column's type, when the player has none yet).
Column ColumnOf(uint32_t view, uint16_t attr, const json& row) {
  Column column{attr, {}};
  Value& value = column.value;
  if (attr == kColumnRank) {
    value.type = kTypeInt32;
    value.number = row.value("rank", 0u);
    return column;
  }
  if (attr == kColumnGamerName) {
    value.type = kTypeUnicode;
    value.data = Utf16Be(row.value("gamertag", std::string()));
    return column;
  }
  const json columns = row.value("columns", json::object());
  const std::string key = std::to_string(attr);
  if (!columns.contains(key)) {
    if (const auto fields = ViewColumns(view)) {
      for (const Field& f : *fields) {
        if (f.attr == attr) value.type = uint8_t(f.property >> 28);
      }
    }
    if (attr == kColumnRating && value.type == kTypeNull) value.type = kTypeInt64;
    return column;
  }
  const json& c = columns[key];
  const json number = c.value("value", json(0));
  value.type = uint8_t(c.value("type", 0));
  switch (value.type) {
    case kTypeInt32: value.number = number.get<int32_t>(); break;
    case kTypeInt64:
    case kTypeDateTime: value.number = number.get<int64_t>(); break;
    case kTypeDouble:
    case kTypeFloat: value.real = number.get<double>(); break;
    case kTypeUnicode:
    case kTypeBinary: value.data = Unhex(c.value("data", std::string())); break;
  }
  return column;
}

Row RowOf(const Spec& spec, const json& row) {
  Row out;
  out.xuid = std::strtoull(row.value("xuid", std::string("0")).c_str(), nullptr, 16);
  out.rank = row.value("rank", 0u);
  out.rating = int64_t(row.value("rating", 0.0));
  out.gamertag = row.value("gamertag", std::string());
  for (uint16_t attr : spec.columns) out.columns.push_back(ColumnOf(spec.view, attr, row));
  return out;
}

// The views of a server read as the specs ask for them, one per spec.
std::vector<View> ViewsOf(const std::vector<Spec>& specs, const json& views) {
  std::vector<View> out;
  for (size_t v = 0; v < specs.size(); ++v) {
    View view{specs[v].view, v < views.size() ? views[v].value("total", 0u) : 0u, {}};
    if (v < views.size()) {
      for (const json& row : views[v].value("rows", json::array())) view.rows.push_back(RowOf(specs[v], row));
    }
    out.push_back(std::move(view));
  }
  return out;
}

json ViewIds(const std::vector<Spec>& specs) {
  json ids = json::array();
  for (const Spec& s : specs) ids.push_back(s.view);
  return ids;
}

std::string Gamertag(const LiveSnapshot& s, uint64_t xuid) {
  if (xuid == s.me.xuid) return s.me.gamertag;
  for (const auto& f : s.friends) {
    if (f.profile.xuid == xuid) return f.profile.gamertag;
  }
  return {};
}

// ------------------------------------------------- the Guide's leaderboards --

constexpr uint32_t kBoardRows = 100;
constexpr auto kBoardRefresh = std::chrono::seconds(10);

struct CachedBoard {
  Board board;
  std::chrono::steady_clock::time_point read_at;
  bool reading = false;
};
std::mutex g_boards_mutex;
std::map<uint32_t, CachedBoard> g_boards;

BoardRow ParseRow(const json& r) {
  return {r.value("rank", 0u), std::strtoull(r.value("xuid", std::string("0")).c_str(), nullptr, 16),
          r.value("gamertag", std::string()), int64_t(r.value("rating", 0.0))};
}

void ReadBoard(uint32_t view_id) {
  const std::string title = HexId(live::TitleId(), 8);
  Board board;
  board.loading = false;
  const json top = Read({{"title_id", title}, {"views", json::array({view_id})}, {"by", "rank"}, {"start", 1}, {"count", kBoardRows}});
  if (top.empty()) {
    board.failed = true;
  } else {
    board.total = top[0].value("total", 0u);
    for (const json& r : top[0].value("rows", json::array())) board.rows.push_back(ParseRow(r));
    // The player's own row when it's below the top ones.
    const uint64_t me = live::Snapshot().me.xuid;
    const bool listed = std::any_of(board.rows.begin(), board.rows.end(), [&](const BoardRow& r) { return r.xuid == me; });
    if (me && !listed && board.total > board.rows.size()) {
      const json mine = Read({{"title_id", title}, {"views", json::array({view_id})}, {"by", "players"}, {"xuids", json::array({HexId(me, 16)})}});
      if (!mine.empty()) {
        for (const json& r : mine[0].value("rows", json::array())) board.rows.push_back(ParseRow(r));
      }
    }
  }
  std::lock_guard lock(g_boards_mutex);
  CachedBoard& cached = g_boards[view_id];
  cached.board = std::move(board);
  cached.read_at = std::chrono::steady_clock::now();
  cached.reading = false;
}

}  // namespace

// XVC2: {magic, version, size}, u16 shared view count, the shared views (u16
// columns, u16 rows, 8 bytes, then 0x20-byte fields, then an XPBM property
// list), u16 view count, the views (u32 id, u32 flags, u16 shared view, u16
// string id, u32).
void ParseSchema(const uint8_t* block, size_t size, const std::function<std::string(uint16_t)>& name_of) {
  constexpr uint32_t kXvc2 = 0x58564332;
  if (!block || size < 14 || Load32(block) != kXvc2) return;
  const uint8_t* p = block;
  const uint8_t* end = block + size;
  auto have = [&](size_t n) { return size_t(end - p) >= n; };

  std::map<uint32_t, std::vector<Field>> schema;
  std::vector<Leaderboard> named;
  p += 12;
  std::vector<std::vector<Field>> shared(Load16(p));
  p += 2;
  for (auto& columns : shared) {
    if (!have(12)) return;
    const uint32_t num_columns = Load16(p), num_rows = Load16(p + 2);
    p += 12;
    for (uint32_t f = 0; f < num_columns + num_rows; ++f, p += 0x20) {
      if (!have(0x20)) return;
      if (f < num_columns) columns.push_back({Load32(p + 4), Load16(p + 0xC), Load16(p + 0x10)});
    }
    if (!have(20) || Load32(p) != 0x5850424D) return;  // XPBM
    const uint32_t properties = Load32(p + 16);
    if (!have(20 + size_t(properties) * 4)) return;
    p += 20 + properties * 4;
  }
  if (!have(2)) return;
  const uint32_t num_views = Load16(p);
  p += 2;
  for (uint32_t v = 0; v < num_views && have(16); ++v, p += 16) {
    const uint32_t id = Load32(p);
    const uint32_t shared_index = Load16(p + 8);
    if (shared_index < shared.size()) schema[id] = shared[shared_index];
    // Unused views keep the XLAST editor's "<String text>" placeholder, and
    // views a game labels itself can be "..." (most of TiP's): only names with
    // a letter or digit in them (any non-ASCII counts) are listed. Admins can
    // name the others on the server.
    std::string name = name_of(Load16(p + 10));
    const bool readable = std::any_of(name.begin(), name.end(), [](char c) {
      return std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80;
    });
    if ((id & 0xFFFF0000) != 0xFFFF0000 && readable && name[0] != '<') named.push_back({id, std::move(name)});
  }
  std::lock_guard lock(g_schema_mutex);
  g_schema = std::move(schema);
  g_named = std::move(named);
  RG_INFO("RexLiveless: {} leaderboard view(s) in the title's SPA", g_schema.size());
}

uint32_t Write(uint64_t xuid, const std::vector<ViewProperties>& views) {
  constexpr uint32_t kSuccess = 0;
  constexpr uint32_t kFunctionFailed = 1627;
  const LiveSnapshot s = live::Snapshot();
  if (xuid != s.me.xuid) {
    // Only the signed-in player's own stats go to the server.
    RG_INFO("RexLiveless: XSessionWriteStats for {:016X} skipped (not this player)", xuid);
    return kSuccess;
  }
  if (const std::string why = WriteBlocked(); !why.empty()) {
    RG_INFO("RexLiveless: XSessionWriteStats refused ({})", why);
    return kFunctionFailed;
  }
  json out = json::array();
  for (const ViewProperties& view : views) {
    const auto columns = ViewColumns(view.view);
    if (!columns) {
      RG_INFO("RexLiveless: stats view {:08X} isn't in the title's SPA; not written", view.view);
      continue;
    }
    json list = json::array();
    for (const Property& property : view.properties) {
      for (const Field& f : *columns) {
        if (f.property != property.id || f.attr == kColumnRank || f.attr == kColumnGamerName ||
            f.attr == kColumnAttachmentSize) {
          continue;
        }
        json c = ValueJson(property.value);
        c["attr"] = f.attr;
        c["op"] = Aggregation(f);
        list.push_back(std::move(c));
      }
    }
    if (!list.empty()) out.push_back({{"id", view.view}, {"columns", std::move(list)}});
  }
  if (out.empty()) return kSuccess;
  RG_INFO("RexLiveless: XSessionWriteStats {} view(s) sent", out.size());
  json body = {{"title_id", HexId(live::TitleId(), 8)}, {"build", live::Build()}, {"views", std::move(out)}};
  std::thread([body = std::move(body)] {
    const auto r = Api("/api/leaderboards/write", body);
    if (r.status == 200) return;
    // Refused (an old build, too many posts): the title was already told it
    // worked, so the player hears why.
    std::string why;
    try {
      if (r.status) why = json::parse(r.body).value("error", "");
    } catch (...) {
    }
    // r.error is only set when there was no response; a refusal's reason is in the body.
    RG_WARN("RexLiveless: couldn't write stats ({} {})", r.status, r.status ? why : r.error);
    if (!why.empty()) TellPlayer(why);
  }).detach();
  return kSuccess;
}

std::vector<View> ReadPlayers(uint32_t title_id, const std::vector<uint64_t>& xuids, const std::vector<Spec>& specs) {
  json hex = json::array();
  for (uint64_t xuid : xuids) hex.push_back(HexId(xuid, 16));
  const json found = Read({{"title_id", HexId(title_id, 8)}, {"views", ViewIds(specs)}, {"by", "players"}, {"xuids", hex}});

  // A row per player, in the order asked, whether or not they're ranked.
  const LiveSnapshot s = live::Snapshot();
  json views = json::array();
  for (size_t v = 0; v < specs.size(); ++v) {
    const json view = v < found.size() ? found[v] : json::object();
    json rows = json::array();
    for (uint64_t xuid : xuids) {
      json row = {{"xuid", HexId(xuid, 16)}, {"gamertag", Gamertag(s, xuid)}, {"rank", 0}, {"rating", 0}};
      for (const json& r : view.value("rows", json::array())) {
        if (std::strtoull(r.value("xuid", std::string("0")).c_str(), nullptr, 16) == xuid) row = r;
      }
      rows.push_back(std::move(row));
    }
    views.push_back({{"total", view.value("total", 0u)}, {"rows", std::move(rows)}});
  }
  RG_INFO("RexLiveless: XUserReadStats {} view(s), {} player(s)", specs.size(), xuids.size());
  return ViewsOf(specs, views);
}

std::vector<View> ReadRange(uint32_t title_id, uint32_t kind, uint64_t pivot, uint32_t rows, const std::vector<Spec>& specs) {
  json query = {{"title_id", HexId(title_id, 8)}, {"views", ViewIds(specs)}, {"count", rows}};
  switch (kind) {
    case 0: query["by"] = "xuid"; query["pivot"] = HexId(pivot, 16); break;
    case 2: query["by"] = "rating"; query["pivot"] = int64_t(pivot); break;
    default: query["by"] = "rank"; query["start"] = uint32_t(pivot); break;
  }
  return ViewsOf(specs, Read(std::move(query)));
}

bool IsStringColumn(uint32_t view, uint16_t attr) {
  if (attr == kColumnGamerName) return true;
  if (const auto columns = ViewColumns(view)) {
    for (const Field& f : *columns) {
      if (f.attr == attr) return (f.property >> 28) == kTypeUnicode || (f.property >> 28) == kTypeBinary;
    }
  }
  return false;
}

std::vector<Leaderboard> Leaderboards() {
  EnsureSchema();
  std::lock_guard lock(g_schema_mutex);
  return g_named;
}

Board TopRows(uint32_t view_id) {
  std::lock_guard lock(g_boards_mutex);
  auto [it, added] = g_boards.try_emplace(view_id);
  CachedBoard& cached = it->second;
  if (!cached.reading && (added || std::chrono::steady_clock::now() - cached.read_at >= kBoardRefresh)) {
    cached.reading = true;
    std::thread(ReadBoard, view_id).detach();
  }
  return cached.board;
}

}  // namespace rexglue_guide::stats
