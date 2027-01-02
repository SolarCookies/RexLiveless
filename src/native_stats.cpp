// Stats and leaderboards for a decompiled title (native.h stats::): the core
// (live_stats.cpp) given the SPA the host hands over, and its values carried
// between native.h's types and the core's.

#include <string>
#include <utility>
#include <vector>

#include "live_stats.h"
#include "log.h"
#include "native_title.h"
#include "rexglue_guide/native.h"
#include "xdbf.h"

namespace rexglue_guide {

namespace stats {

// A native host gives the schema itself (native::stats::SetSpa), so there is
// nothing to load and no setting to block scores. A refusal is logged.
void EnsureSchema() {}

std::string WriteBlocked() {
  return {};
}

void TellPlayer(const std::string& text) {
  RG_WARN("RexLiveless: {}", text);
}

}  // namespace stats

namespace native::stats {

namespace {

namespace core = rexglue_guide::stats;

core::Value CoreValue(const Value& value) {
  return {value.type, value.number, value.real, value.data};
}

Value HostValue(const core::Value& value) {
  return {value.type, value.number, value.real, value.data};
}

std::vector<core::Spec> CoreSpecs(const std::vector<Spec>& specs) {
  std::vector<core::Spec> out;
  for (const Spec& spec : specs) out.push_back({spec.view, spec.columns});
  return out;
}

std::vector<View> HostViews(const std::vector<core::View>& views) {
  std::vector<View> out;
  for (const core::View& view : views) {
    View host{view.id, view.total, {}};
    for (const core::Row& row : view.rows) {
      Row host_row{row.xuid, row.rank, row.rating, row.gamertag, {}};
      for (const core::Column& column : row.columns) host_row.columns.push_back({column.id, HostValue(column.value)});
      host.rows.push_back(std::move(host_row));
    }
    out.push_back(std::move(host));
  }
  return out;
}

}  // namespace

bool SetSpa(std::vector<uint8_t> bytes) {
  constexpr uint64_t kXvc2 = 0x58564332;
  title::SetSpa(bytes);
  const Xdbf xdbf(bytes);
  size_t size = 0;
  const uint8_t* xvc2 = xdbf.valid() ? xdbf.Entry(Xdbf::kMetadata, kXvc2, &size) : nullptr;
  if (!xvc2) {
    RG_WARN("RexLiveless: the SPA given is no XDBF with an XVC2 table; no stats views");
    return false;
  }
  const uint32_t language = xdbf.DefaultLanguage();
  core::ParseSchema(xvc2, size, [&](uint16_t id) { return xdbf.String(language, id); });
  return true;
}

uint32_t Write(uint64_t xuid, const std::vector<ViewProperties>& views) {
  std::vector<core::ViewProperties> out;
  for (const ViewProperties& view : views) {
    core::ViewProperties core_view{view.view, {}};
    for (const Property& property : view.properties) core_view.properties.push_back({property.id, CoreValue(property.value)});
    out.push_back(std::move(core_view));
  }
  return core::Write(xuid, out);
}

std::vector<View> ReadPlayers(uint32_t title_id, const std::vector<uint64_t>& xuids, const std::vector<Spec>& specs) {
  return HostViews(core::ReadPlayers(title_id, xuids, CoreSpecs(specs)));
}

std::vector<View> Enumerate(uint32_t title_id, Pivot by, uint64_t pivot, uint32_t rows, const std::vector<Spec>& specs) {
  const uint32_t kind = by == Pivot::kXuid ? 0 : by == Pivot::kRank ? 1 : 2;
  return HostViews(core::ReadRange(title_id, kind, pivot, rows, CoreSpecs(specs)));
}

bool IsStringColumn(uint32_t view, uint16_t column) {
  return core::IsStringColumn(view, column);
}

}  // namespace native::stats

}  // namespace rexglue_guide
