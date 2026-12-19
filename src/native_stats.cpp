// Stats and leaderboards for a decompiled title (native.h stats::): the core
// (live_stats.cpp) given the SPA the host hands over, and its values carried
// between native.h's types and the core's. The SPA's XDBF is read here: the
// rexglue runtime's reader is not in a native host.

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "live_stats.h"
#include "log.h"
#include "rexglue_guide/native.h"

namespace rexglue_guide {

namespace stats {

// A native host gives the schema itself (native::stats::SetSpa), so there is
// nothing to load, no Guide setting to block scores, and no Guide to tell the
// player through: a refusal is logged.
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

uint16_t Load16(const uint8_t* p) {
  return uint16_t((p[0] << 8) | p[1]);
}

uint32_t Load32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

uint64_t Load64(const uint8_t* p) {
  return (uint64_t(Load32(p)) << 32) | Load32(p + 4);
}

// An XDBF: {magic, version, entry table length, entry count, free table
// length, free count}, the entries (u16 section, u64 id, u32 offset, u32
// size), the free table (8 bytes each), then the entries' data.
class Xdbf {
 public:
  static constexpr uint16_t kMetadata = 1;
  static constexpr uint16_t kStringTable = 3;

  explicit Xdbf(const std::vector<uint8_t>& bytes) : bytes_(bytes) {
    constexpr uint32_t kMagic = 0x58444246;  // XDBF
    constexpr size_t kHeader = 24, kEntry = 18, kFree = 8;
    if (bytes_.size() < kHeader || Load32(bytes_.data()) != kMagic) return;
    const uint32_t table = Load32(bytes_.data() + 8), count = Load32(bytes_.data() + 12), free = Load32(bytes_.data() + 16);
    entries_ = bytes_.data() + kHeader;
    count_ = count;
    data_ = kHeader + size_t(table) * kEntry + size_t(free) * kFree;
    valid_ = count <= table && data_ <= bytes_.size();
  }

  bool valid() const { return valid_; }

  // An entry's data, or null with *size 0 when there is none (or it runs past the end).
  const uint8_t* Entry(uint16_t section, uint64_t id, size_t* size) const {
    *size = 0;
    for (uint32_t i = 0; valid_ && i < count_; ++i) {
      const uint8_t* e = entries_ + size_t(i) * 18;
      if (Load16(e) != section || Load64(e + 2) != id) continue;
      const size_t offset = data_ + Load32(e + 10), length = Load32(e + 14);
      if (offset + length > bytes_.size()) return nullptr;
      *size = length;
      return bytes_.data() + offset;
    }
    return nullptr;
  }

  // The default language (the XSTC entry), English when there is none.
  uint32_t DefaultLanguage() const {
    constexpr uint64_t kXstc = 0x58535443;
    size_t size = 0;
    const uint8_t* xstc = Entry(kMetadata, kXstc, &size);
    return xstc && size >= 16 ? Load32(xstc + 12) : 1;
  }

  // A string of a language's XSTR table ({magic, version, size, u16 count, then u16 id, u16 length, UTF-8}), empty
  // when it has none.
  std::string String(uint32_t language, uint16_t id) const {
    size_t size = 0;
    const uint8_t* table = Entry(kStringTable, language, &size);
    if (!table || size < 14) return {};
    const uint32_t count = Load16(table + 12);
    size_t p = 14;
    for (uint32_t i = 0; i < count && p + 4 <= size; ++i) {
      const uint16_t string_id = Load16(table + p), length = Load16(table + p + 2);
      p += 4;
      if (p + length > size) return {};
      if (string_id == id) return std::string(reinterpret_cast<const char*>(table + p), length);
      p += length;
    }
    return {};
  }

 private:
  const std::vector<uint8_t>& bytes_;
  const uint8_t* entries_ = nullptr;
  uint32_t count_ = 0;
  size_t data_ = 0;
  bool valid_ = false;
};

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
