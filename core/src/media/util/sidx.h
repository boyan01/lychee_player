#ifndef LYCHEE_MEDIA_UTIL_SIDX_H_
#define LYCHEE_MEDIA_UTIL_SIDX_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lychee {

struct SidxEntry {
  int64_t offset = 0;
  uint32_t size = 0;
  int64_t pts_ticks = 0;
  uint32_t duration_ticks = 0;
};

// Parsed ISO BMFF Segment Index ('sidx', ISO/IEC 14496-12 8.16.3).
struct SidxBox {
  uint32_t reference_id = 0;
  int64_t timescale = 0;
  uint64_t first_offset = 0;
  int64_t end_offset = 0;
  std::vector<SidxEntry> entries;
};

// Parses a full 'sidx' box starting at |box_offset| in the media resource.
// Returns false if the box is malformed, empty, or hierarchical.
bool ParseSidxBox(const uint8_t* data,
                  size_t size,
                  int64_t box_offset,
                  SidxBox* out);

// Parses the payload of a 'sidx' box (after the 8- or 16-byte box header)
// whose box ends at |box_end_offset| in the media resource.
bool ParseSidxPayload(const uint8_t* payload,
                      size_t size,
                      int64_t box_end_offset,
                      SidxBox* out);

}  // namespace lychee

#endif  // LYCHEE_MEDIA_UTIL_SIDX_H_
