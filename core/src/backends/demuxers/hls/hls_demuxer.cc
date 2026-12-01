#define LOG_TAG "hls"

#include "backends/demuxers/hls/hls_demuxer.h"

#include <cstring>

namespace lychee {

HlsDemuxer::HlsDemuxer() {
  demuxer_.set_format_name("hls");
  demuxer_.set_playlist_parser(ParseHlsPlaylist);
}

HlsDemuxer::~HlsDemuxer() = default;

// static
bool HlsDemuxer::Detect(const uint8_t* data, size_t size) {
  if (size >= 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0) {
    data += 3;
    size -= 3;
  }
  return size >= 7 && memcmp(data, "#EXTM3U", 7) == 0;
}

}  // namespace lychee
