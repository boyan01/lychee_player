#ifndef LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_
#define LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_

#include <cstddef>
#include <cstdint>

#include "backends/demuxers/segmented/segmented_demuxer.h"

namespace lychee {

// HTTP Live Streaming (RFC 8216) with MPEG-TS or fragmented MP4
// (EXT-X-MAP) segments, for builds without FFmpeg. Parses M3U8 playlists and
// inherits SegmentedDemuxer for playback, adaptation, live reload, and segment
// reading.
class HlsDemuxer : public SegmentedDemuxer {
 public:
  HlsDemuxer();
  ~HlsDemuxer() override;

  // Whether |data| (the input's first bytes) is an M3U playlist.
  static bool Detect(const uint8_t* data, size_t size);
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_DEMUXER_H_
