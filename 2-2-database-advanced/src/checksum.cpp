#include <array>
#include <cstring>

#include "common.hpp"

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

namespace kvdb {

#if defined(__ARM_FEATURE_CRC32)

uint32_t checksum32(const void* data, size_t len, uint32_t seed) {
  const auto* p = static_cast<const unsigned char*>(data);
  uint32_t crc = ~seed;
  while (len >= 8) {
    uint64_t word;
    std::memcpy(&word, p, sizeof(word));
    crc = __crc32cd(crc, word);
    p += 8;
    len -= 8;
  }
  while (len > 0) {
    crc = __crc32cb(crc, *p++);
    --len;
  }
  return ~crc;
}

#else

namespace {

std::array<uint32_t, 256> build_table() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int bit = 0; bit < 8; ++bit) c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
    table[i] = c;
  }
  return table;
}

}  // namespace

uint32_t checksum32(const void* data, size_t len, uint32_t seed) {
  static const std::array<uint32_t, 256> table = build_table();
  const auto* p = static_cast<const unsigned char*>(data);
  uint32_t crc = ~seed;
  for (size_t i = 0; i < len; ++i) crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
  return ~crc;
}

#endif

}  // namespace kvdb
