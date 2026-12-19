#pragma once
// Xbox LIVE stats and leaderboards, backed by RexLiveless (live_stats.cpp).
// The rexglue runtime's XGI messages and XamUserCreateStatsEnumerator marshal
// onto these from guest memory (live_stats_xam.cpp); a native host calls them
// through native.h (native_stats.cpp).
//
// A title writes stats as properties per view and reads them back as columns.
// Which property feeds which column, and how it aggregates, is in the title's
// SPA (the XVC2 table, compiled from its XLAST): the core maps properties to
// columns from it and the server keeps one row per player per view.
//
// Special columns: 0xFFFF rank, 0xFFFE rating (orders the view), 0xFFFD gamer
// name, 0xFFFA attachment size.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rexglue_guide::stats {

constexpr uint16_t kColumnRank = 0xFFFF;
constexpr uint16_t kColumnRating = 0xFFFE;
constexpr uint16_t kColumnGamerName = 0xFFFD;
constexpr uint16_t kColumnAttachmentSize = 0xFFFA;

// XUSER_DATA types.
constexpr uint8_t kTypeInt32 = 1, kTypeInt64 = 2, kTypeDouble = 3, kTypeUnicode = 4, kTypeFloat = 5,
                  kTypeBinary = 6, kTypeDateTime = 7, kTypeNull = 0xFF;

// ------------------------------------------------------------------ schema --

// Reads the title's XVC2 table (the SPA's stats views), naming the views
// through `name` (a string id of the SPA's string table, in its default
// language). Called once, by the mode's EnsureSchema or a native host.
void ParseSchema(const uint8_t* xvc2, size_t size, const std::function<std::string(uint16_t)>& name);

// What each mode provides (live_stats_xam.cpp, native_stats.cpp):
// the schema loaded if it can be (the running title's XDBF with rexglue; a
// native host gives it through native.h instead); why leaderboard scores
// can't be posted now (empty when they can); and a refused write told to the
// player.
void EnsureSchema();
std::string WriteBlocked();
void TellPlayer(const std::string& text);

// ------------------------------------------------------------------ values --

// An XUSER_DATA value: its type, a number (the integer types and date times),
// a real (double and float) or the bytes of a string or blob as the console
// keeps them (a string's UTF-16BE, with its terminator).
struct Value {
  uint8_t type = kTypeNull;
  int64_t number = 0;
  double real = 0.0;
  std::vector<uint8_t> data;
};

// ----------------------------------------------------------------- writing --

// A property written to a view (XSESSION_VIEW_PROPERTIES' XUSER_PROPERTY).
struct Property {
  uint32_t id = 0;
  Value value;
};

struct ViewProperties {
  uint32_t view = 0;
  std::vector<Property> properties;
};

// XSessionWriteStats: a player's properties per view, mapped to the views'
// columns and sent to the server in the background. Only the signed-in
// player's own stats are sent. The console's result.
uint32_t Write(uint64_t xuid, const std::vector<ViewProperties>& views);

// ----------------------------------------------------------------- reading --

// XUSER_STATS_SPEC: a view and the columns asked of it.
struct Spec {
  uint32_t view = 0;
  std::vector<uint16_t> columns;
};

// XUSER_STATS_COLUMN, XUSER_STATS_ROW and XUSER_STATS_VIEW as they are read:
// a row's columns are the spec's, in its order.
struct Column {
  uint16_t id = 0;
  Value value;
};

struct Row {
  uint64_t xuid = 0;
  uint32_t rank = 0;
  int64_t rating = 0;
  std::string gamertag;
  std::vector<Column> columns;
};

struct View {
  uint32_t id = 0;
  uint32_t total = 0;
  std::vector<Row> rows;
};

// XUserReadStats: a row per player in the order asked, whether or not they're
// ranked (unranked players come back with empty columns). One view per spec.
std::vector<View> ReadPlayers(uint32_t title_id, const std::vector<uint64_t>& xuids, const std::vector<Spec>& specs);

// XUserCreateStatsEnumeratorByXuid (kind 0, the rows around that player),
// ByRank (1, from that rank) and ByRating (2, from that rating): up to `rows`
// rows of each view, as the server has them.
std::vector<View> ReadRange(uint32_t title_id, uint32_t kind, uint64_t pivot, uint32_t rows, const std::vector<Spec>& specs);

// Whether a column holds a string (the gamer name, or a unicode or binary
// property), for the size a results buffer needs.
bool IsStringColumn(uint32_t view, uint16_t column);

// --------------------------------------------- the Guide's leaderboards --

// The running title's leaderboards that have a name in its SPA, in its order.
struct Leaderboard {
  uint32_t id;
  std::string name;
};
std::vector<Leaderboard> Leaderboards();

struct BoardRow {
  uint32_t rank = 0;
  uint64_t xuid = 0;
  std::string gamertag;
  int64_t rating = 0;
};
struct Board {
  bool loading = true;
  bool failed = false;
  uint32_t total = 0;
  std::vector<BoardRow> rows;  // the top rows, then the player's own if lower
};
// A leaderboard as last read from the server. Reads it in the background when
// it's missing or older than a few seconds, so call it every frame.
Board TopRows(uint32_t view_id);

// XGI messages (app 0xFB) with their marshaled buffers (live_stats_xam.cpp);
// both return a Win32 error code.
uint32_t WriteStats(const uint8_t* buf);  // XSessionWriteStats (0x000B0025)
uint32_t ReadStats(const uint8_t* buf);   // XUserReadStats (0x000B0021)

}  // namespace rexglue_guide::stats
