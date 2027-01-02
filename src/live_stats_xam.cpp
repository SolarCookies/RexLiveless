// Xbox LIVE stats and leaderboards for a recompiled title (rexglue only): the
// XGI messages' and XamUserCreateStatsEnumerator's guest structures marshaled
// onto the core (live_stats.cpp), and the schema read from the running
// title's XDBF.

#include "live_stats.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/filesystem/xdbf.h>
#include <rex/kernel/title_runtime.h>

#include "enumerator.h"
#include "guest.h"
#include "live.h"
#include "log.h"

using namespace rexglue_guide::guest;

namespace rexglue_guide::stats {
namespace {

constexpr uint32_t kSuccess = 0;
constexpr uint32_t kNoMoreFiles = 18;

// Guest structure sizes.
constexpr uint32_t kSpecSize = 0x88;      // XUSER_STATS_SPEC: view, count, WORD columns[64]
constexpr uint32_t kSpecMaxColumns = 64;
constexpr uint32_t kResultsSize = 8;      // XUSER_STATS_READ_RESULTS
constexpr uint32_t kViewSize = 0x10;      // XUSER_STATS_VIEW
constexpr uint32_t kRowSize = 0x30;       // XUSER_STATS_ROW
constexpr uint32_t kColumnSize = 0x18;    // XUSER_STATS_COLUMN
constexpr uint32_t kPropertySize = 0x18;  // XUSER_PROPERTY
constexpr uint32_t kStringBudget = 64;    // bytes per string column in an enumerator's buffer

// ----------------------------------------------------------------- writing --

// One guest XUSER_PROPERTY: its id, and its XUSER_DATA (type at +8, value at +0x10).
Property PropertyOf(const uint8_t* prop) {
  Property property{Load32(prop), {}};
  Value& value = property.value;
  value.type = prop[8];
  const uint8_t* v = prop + 0x10;
  switch (value.type) {
    case kTypeInt32: value.number = int32_t(Load32(v)); break;
    case kTypeInt64:
    case kTypeDateTime: value.number = int64_t(Load64(v)); break;
    case kTypeDouble: value.real = std::bit_cast<double>(Load64(v)); break;
    case kTypeFloat: value.real = double(std::bit_cast<float>(Load32(v))); break;
    case kTypeUnicode:
    case kTypeBinary:
      if (const uint8_t* data = At(Load32(v + 4))) value.data.assign(data, data + std::min<uint32_t>(Load32(v), 1024));
      break;
  }
  return property;
}

// ----------------------------------------------------------------- reading --

std::vector<Spec> ReadSpecs(uint32_t specs_ptr, uint32_t count) {
  std::vector<Spec> specs;
  const uint8_t* p = At(specs_ptr);
  for (uint32_t i = 0; p && i < count && i < 64; ++i, p += kSpecSize) {
    Spec s{Load32(p), {}};
    for (uint32_t c = 0; c < Load32(p + 4) && c < kSpecMaxColumns; ++c) s.columns.push_back(Load16(p + 8 + c * 2));
    specs.push_back(std::move(s));
  }
  return specs;
}

// Guest memory for strings: after the results while the buffer lasts, then
// the system heap.
struct Space {
  uint32_t next, end;
  uint32_t Alloc(uint32_t size) {
    size = (size + 7) & ~7u;
    if (next + size <= end) {
      const uint32_t p = next;
      next += size;
      return p;
    }
    return SystemHeapAlloc(size);
  }
};

void WriteData(uint8_t* value, Space& space, const std::vector<uint8_t>& data) {
  const uint32_t ptr = data.empty() ? 0 : space.Alloc(uint32_t(data.size()));
  if (uint8_t* dst = At(ptr)) std::memcpy(dst, data.data(), data.size());
  Store32(value, ptr ? uint32_t(data.size()) : 0);
  Store32(value + 4, ptr);
}

// One XUSER_STATS_COLUMN: {WORD id, XUSER_DATA (type at +8, value at +0x10)}.
void WriteColumn(uint8_t* col, Space& space, const Column& column) {
  std::memset(col, 0, kColumnSize);
  Store16(col, column.id);
  const Value& v = column.value;
  uint8_t* value = col + 0x10;
  col[8] = v.type;
  switch (v.type) {
    case kTypeInt32: Store32(value, uint32_t(int32_t(v.number))); break;
    case kTypeInt64:
    case kTypeDateTime: Store64(value, uint64_t(v.number)); break;
    case kTypeDouble: Store64(value, std::bit_cast<uint64_t>(v.real)); break;
    case kTypeFloat: Store32(value, std::bit_cast<uint32_t>(float(v.real))); break;
    case kTypeUnicode:
    case kTypeBinary: WriteData(value, space, v.data); break;
  }
}

// Lays out XUSER_STATS_READ_RESULTS at out_ptr: header, the views, their
// rows, their columns, then strings. Returns the number of rows written.
uint32_t WriteResults(uint32_t out_ptr, uint32_t out_size, const std::vector<View>& views) {
  uint8_t* out = At(out_ptr);
  const uint32_t views_ptr = out_ptr + kResultsSize;
  uint32_t next = views_ptr + uint32_t(views.size()) * kViewSize;
  uint32_t total_rows = 0;
  std::vector<uint32_t> rows_ptrs;
  for (const View& view : views) {
    const uint32_t columns = view.rows.empty() ? 0 : uint32_t(view.rows[0].columns.size());
    rows_ptrs.push_back(next);
    next += uint32_t(view.rows.size()) * (kRowSize + columns * kColumnSize);
  }
  Space space{next, out_ptr + out_size};
  Store32(out, uint32_t(views.size()));
  Store32(out + 4, views.empty() ? 0 : views_ptr);
  for (size_t v = 0; v < views.size(); ++v) {
    const View& view = views[v];
    uint8_t* dst_view = At(views_ptr + uint32_t(v) * kViewSize);
    Store32(dst_view, view.id);
    Store32(dst_view + 4, view.total);
    Store32(dst_view + 8, uint32_t(view.rows.size()));
    Store32(dst_view + 0xC, view.rows.empty() ? 0 : rows_ptrs[v]);
    const uint32_t columns_ptr = rows_ptrs[v] + uint32_t(view.rows.size()) * kRowSize;
    for (size_t r = 0; r < view.rows.size(); ++r) {
      const Row& row = view.rows[r];
      uint8_t* dst = At(rows_ptrs[v] + uint32_t(r) * kRowSize);
      std::memset(dst, 0, kRowSize);
      Store64(dst, row.xuid);
      Store32(dst + 8, row.rank);
      Store64(dst + 0x10, uint64_t(row.rating));
      std::memcpy(dst + 0x18, row.gamertag.data(), std::min<size_t>(row.gamertag.size(), 15));
      const uint32_t row_columns = columns_ptr + uint32_t(r * row.columns.size()) * kColumnSize;
      Store32(dst + 0x28, uint32_t(row.columns.size()));
      Store32(dst + 0x2C, row.columns.empty() ? 0 : row_columns);
      for (size_t c = 0; c < row.columns.size(); ++c) {
        WriteColumn(At(row_columns + uint32_t(c) * kColumnSize), space, row.columns[c]);
      }
    }
    total_rows += uint32_t(view.rows.size());
  }
  return total_rows;
}

// A stats enumerator: one XEnumerate returns the whole XUSER_STATS_READ_RESULTS
// (every view asked for), read from the server when it's called.
class StatsEnumerator : public enumerator::Enumerator {
 public:
  StatsEnumerator(uint32_t size, uint32_t title_id, uint32_t kind, uint64_t pivot, uint32_t rows, std::vector<Spec> specs)
      : Enumerator(1, size), size_(size), title_id_(title_id), kind_(kind), pivot_(pivot), rows_(rows), specs_(std::move(specs)) {}

  uint32_t WriteItems(uint32_t buffer_ptr, uint8_t* buffer_data, uint32_t* written_count) override {
    if (done_) return kNoMoreFiles;
    done_ = true;
    std::memset(buffer_data, 0, size_);
    const uint32_t rows = WriteResults(buffer_ptr, size_, ReadRange(title_id_, kind_, pivot_, rows_, specs_));
    if (written_count) *written_count = rows;
    return kSuccess;
  }

 private:
  uint32_t size_;
  uint32_t title_id_;
  uint32_t kind_;
  uint64_t pivot_;
  uint32_t rows_;
  std::vector<Spec> specs_;
  bool done_ = false;
};

std::once_flag g_schema_once;

}  // namespace

// The schema from the running title's XDBF, its views named in its default
// language.
void EnsureSchema() {
  std::call_once(g_schema_once, [] {
    constexpr uint64_t kXvc2 = 0x58564332;
    rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
    const auto xdbf = runtime ? runtime->GetTitleXDBF() : nullptr;
    if (!xdbf || !xdbf->IsValid()) return;
    const auto block = xdbf->GetEntry(rex::filesystem::XDBFSection::kMetadata, kXvc2);
    if (!block) return;
    ParseSchema(block.buffer, block.size, [&](uint16_t id) { return xdbf->GetStringTableEntry(xdbf->GetDefaultLanguage(), id); });
  });
}

std::string WriteBlocked() {
  return live::LeaderboardBlocked();
}

// A refused write: the title was already told it worked, so the player hears
// why from the Guide.
void TellPlayer(const std::string& text) {
  live::Post([text](Backend& b) {
    if (b.on_notification) b.on_notification({.text = text});
  });
}

// XSessionWriteStats: {session, padding, XUID (aligned, at +8), view count,
// XSESSION_VIEW_PROPERTIES* (view id, property count, XUSER_PROPERTY*)}, 0x18
// bytes (Nuts & Bolts' XSessionWriteStats, sub_82C52200, std's the XUID at +8).
uint32_t WriteStats(const uint8_t* buf) {
  const uint64_t xuid = Load64(buf + 8);
  const uint32_t num_views = Load32(buf + 16);
  const uint8_t* views = At(Load32(buf + 20));
  std::vector<ViewProperties> written;
  for (uint32_t v = 0; views && v < num_views && v < 64; ++v) {
    const uint8_t* view = views + v * 12;
    ViewProperties out{Load32(view), {}};
    if (const uint8_t* props = At(Load32(view + 8))) {
      for (uint32_t i = 0; i < Load32(view + 4) && i < 64; ++i) out.properties.push_back(PropertyOf(props + i * kPropertySize));
    }
    written.push_back(std::move(out));
  }
  return Write(xuid, written);
}

// XUserReadStats: {title id, XUID count, XUID*, spec count, XUSER_STATS_SPEC*,
// results buffer size, XUSER_STATS_READ_RESULTS*}. The title has already
// checked the buffer is big enough for every player having a row. Players
// without one come back unranked with empty columns.
uint32_t ReadStats(const uint8_t* buf) {
  const uint32_t title_id = Load32(buf);
  const uint32_t num_xuids = std::min<uint32_t>(Load32(buf + 4), 100);
  const uint8_t* xuids = At(Load32(buf + 8));
  const auto specs = ReadSpecs(Load32(buf + 16), Load32(buf + 12));
  const uint32_t out_size = Load32(buf + 20);
  const uint32_t out_ptr = Load32(buf + 24);
  if (!At(out_ptr) || !xuids) return kSuccess;
  std::vector<uint64_t> players;
  for (uint32_t i = 0; i < num_xuids; ++i) players.push_back(Load64(xuids + i * 8));
  WriteResults(out_ptr, out_size, ReadPlayers(title_id, players, specs));
  return kSuccess;
}

}  // namespace rexglue_guide::stats

using namespace rexglue_guide::stats;

// XamUserCreateStatsEnumerator(title id, kind, pivot, rows, spec count,
// XUSER_STATS_SPEC*, DWORD* buffer size, HANDLE*): behind
// XUserCreateStatsEnumeratorByXuid (kind 0, pivot XUID), ByRank (1, first
// rank) and ByRating (2, rating). The runtime's is a stub.
extern "C" REX_FUNC(__imp__XamUserCreateStatsEnumerator) {
  const rexglue_guide::LiveSnapshot s = rexglue_guide::live::Snapshot();
  uint8_t* size_out = At(ctx.r9.u32);
  uint8_t* handle_out = At(ctx.r10.u32);
  if (!s.signed_in || !handle_out) return CallOriginal("__imp__XamUserCreateStatsEnumerator", ctx, base);
  const uint32_t title_id = ctx.r3.u32, kind = ctx.r4.u32;
  const uint64_t pivot = ctx.r5.u64;
  const uint32_t num_rows = std::min<uint32_t>(ctx.r6.u32, 100);
  auto specs = ReadSpecs(ctx.r8.u32, ctx.r7.u32);

  // Room for every view full, strings included.
  uint32_t size = kResultsSize + uint32_t(specs.size()) * kViewSize;
  for (const Spec& spec : specs) {
    uint32_t strings = 0;
    for (uint16_t c : spec.columns) strings += IsStringColumn(spec.view, c) ? kStringBudget : 0;
    size += num_rows * (kRowSize + uint32_t(spec.columns.size()) * kColumnSize + strings);
  }

  const uint32_t handle = rexglue_guide::enumerator::Create(
      std::make_unique<StatsEnumerator>(size, title_id, kind, pivot, num_rows, std::move(specs)), 0, 0xFB, 0, 0, 0);
  if (!handle) return Return(ctx, 0x80004005);
  if (size_out) Store32(size_out, size);
  Store32(handle_out, handle);
  Return(ctx, kSuccess);
}
