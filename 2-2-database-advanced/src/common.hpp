// Shared types and constants for the storage engine.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace kvdb {

using PageId = uint32_t;
using Lsn = uint64_t;  // byte position in the log; a record's LSN is the position just past its end

constexpr size_t kPageSize = 4096;
constexpr PageId kMetaPageId = 0;    // allocator state and tree settings
constexpr PageId kAnchorPageId = 1;  // root pointer; its latch guards root changes
constexpr PageId kNoPage = 0;        // page 0 is never a child or a sibling, so 0 can mean "none"

class DbError : public std::runtime_error {
 public:
  explicit DbError(const std::string& what) : std::runtime_error(what) {}
};

// CRC-32C. Uses the ARMv8 CRC instructions when the compiler targets them.
uint32_t checksum32(const void* data, size_t len, uint32_t seed = 0);

}  // namespace kvdb
