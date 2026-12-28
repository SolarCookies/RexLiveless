#pragma once
// Reads an XDBF, the container of a title's SPA (its strings, pictures,
// achievements and stats schema), for a native host: the rexglue runtime's
// reader is not there.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rexglue_guide::native {

inline uint16_t Load16(const uint8_t* p) {
  return uint16_t((p[0] << 8) | p[1]);
}

inline uint32_t Load32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

inline uint64_t Load64(const uint8_t* p) {
  return (uint64_t(Load32(p)) << 32) | Load32(p + 4);
}

// An XDBF: {magic, version, entry table length, entry count, free table
// length, free count}, the entries (u16 section, u64 id, u32 offset, u32
// size), the free table (8 bytes each), then the entries' data. The bytes it is
// given outlive it.
class Xdbf {
 public:
  static constexpr uint16_t kMetadata = 1;
  static constexpr uint16_t kImage = 2;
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

}  // namespace rexglue_guide::native
