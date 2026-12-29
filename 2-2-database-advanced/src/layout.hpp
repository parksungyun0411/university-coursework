// On-disk page format. Every page starts with the same 32-byte header.
//
//   leaf   : header + Entry{key, value}[count], sorted by key; `link` is the right neighbour leaf
//   inner  : header + Entry{key, child}[count]; `link` is the child for keys below entries[0].key,
//            entries[i].value is the child for keys in [entries[i].key, entries[i+1].key)
//   meta   : header + MetaBody   (page 0)
//   anchor : header + AnchorBody (page 1)
//   free   : header only; `link` is the next free page
#pragma once

#include <cstring>

#include "common.hpp"

namespace kvdb {

enum class PageKind : uint16_t { kBlank = 0, kMeta = 1, kAnchor = 2, kInner = 3, kLeaf = 4, kFree = 5 };

struct PageHeader {
  uint32_t checksum;  // CRC of bytes [4, kPageSize), filled in when the page is written to disk
  uint32_t self;      // id of this page, catches misdirected writes
  uint64_t lsn;       // end LSN of the last log record that changed the page
  uint16_t kind;
  uint16_t count;  // entries in use
  uint16_t level;  // 0 for leaves; an inner node is one above its children
  uint16_t unused;
  uint32_t link;
  uint32_t unused2;
};
static_assert(sizeof(PageHeader) == 32, "header must stay 32 bytes");

struct Entry {
  uint64_t key;
  uint64_t value;
};

constexpr size_t kMaxEntries = (kPageSize - sizeof(PageHeader)) / sizeof(Entry);  // 254

struct MetaBody {
  uint32_t magic;
  uint32_t version;
  uint32_t page_size;
  uint16_t leaf_max;
  uint16_t inner_max;
  uint32_t page_count;  // pages [0, page_count) are in use or on the free list
  uint32_t free_head;
};

struct AnchorBody {
  uint32_t root;
  uint16_t root_level;
  uint16_t unused;
};

constexpr uint32_t kMetaMagic = 0x4B564442u;
constexpr uint32_t kFormatVersion = 1;

inline PageHeader* hdr(unsigned char* page) { return reinterpret_cast<PageHeader*>(page); }
inline const PageHeader* hdr(const unsigned char* page) {
  return reinterpret_cast<const PageHeader*>(page);
}
inline Entry* slots(unsigned char* page) {
  return reinterpret_cast<Entry*>(page + sizeof(PageHeader));
}
inline const Entry* slots(const unsigned char* page) {
  return reinterpret_cast<const Entry*>(page + sizeof(PageHeader));
}
inline MetaBody* meta_of(unsigned char* page) {
  return reinterpret_cast<MetaBody*>(page + sizeof(PageHeader));
}
inline const MetaBody* meta_of(const unsigned char* page) {
  return reinterpret_cast<const MetaBody*>(page + sizeof(PageHeader));
}
inline AnchorBody* anchor_of(unsigned char* page) {
  return reinterpret_cast<AnchorBody*>(page + sizeof(PageHeader));
}
inline const AnchorBody* anchor_of(const unsigned char* page) {
  return reinterpret_cast<const AnchorBody*>(page + sizeof(PageHeader));
}

inline PageKind kind_of(const unsigned char* page) { return static_cast<PageKind>(hdr(page)->kind); }

// Number of leading bytes that carry information. Log records store only this prefix and
// recovery zero-fills the rest of the page.
inline size_t used_bytes(const unsigned char* page) {
  switch (kind_of(page)) {
    case PageKind::kLeaf:
    case PageKind::kInner:
      return sizeof(PageHeader) + hdr(page)->count * sizeof(Entry);
    case PageKind::kMeta:
      return sizeof(PageHeader) + sizeof(MetaBody);
    case PageKind::kAnchor:
      return sizeof(PageHeader) + sizeof(AnchorBody);
    default:
      return sizeof(PageHeader);
  }
}

inline bool all_zero(const unsigned char* page) {
  static const unsigned char zeros[kPageSize] = {};
  return std::memcmp(page, zeros, kPageSize) == 0;
}

}  // namespace kvdb
