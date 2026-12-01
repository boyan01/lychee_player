#ifndef LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_MOOV_H_
#define LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_MOOV_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "backends/demuxers/mp4/mp4_types.h"
#include "media/demuxer.h"

namespace lychee {

namespace mp4 {

struct MoovResult {
  MediaInfo media_info;
  std::vector<Track> tracks;
  bool fragmented = false;
  int64_t fragment_duration = kNoTimestamp;
};

// Parses a moov box payload into tracks, MediaInfo, and fragmentation flags.
bool ParseMoov(const uint8_t* data,
               size_t size,
               int64_t file_size,
               MoovResult* out,
               std::string* error);

}  // namespace mp4

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_MOOV_H_
