#ifndef LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_
#define LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_

#include <cstdint>
#include <string>
#include <vector>

#include "backends/demuxers/segmented/segmented_playlist.h"

namespace lychee {

// HLS playlist terminology aliases mapped onto segmented playlist types.
using HlsVariant = MediaVariant;
using HlsRendition = MediaRendition;
using HlsKey = SegmentKey;
using HlsMap = SegmentMap;
using HlsSegment = MediaSegment;
using HlsPlaylist = MediaPlaylist;

// The IV to decrypt with: |key|'s, or else (RFC 8216 5.2) |sequence|, the
// segment's media sequence number, big-endian.
inline void HlsIv(const HlsKey& key, int64_t sequence, uint8_t iv[16]) {
  SegmentIv(key, sequence, iv);
}

// Parses |text|, resolving URLs against |base_url| (the playlist's URL
// after redirects). False with |error| set if it is not a playlist.
bool ParseHlsPlaylist(const std::string& text,
                      const std::string& base_url,
                      HlsPlaylist* playlist,
                      std::string* error);

// Whether this build decodes every codec of a CODECS attribute (H.264,
// HEVC, AAC); true without one.
inline bool HlsCodecsDecodable(const std::string& codecs) {
  return SegmentedCodecsDecodable(codecs);
}

// The variant to play: the highest bandwidth among those whose CODECS
// this build decodes (H.264, HEVC, AAC; any without CODECS), the larger
// picture on a tie; at most |max_bandwidth| if that is above 0 (the
// lowest if all are above it). -1 if there are none.
inline int PickHlsVariant(const std::vector<HlsVariant>& variants,
                          int64_t max_bandwidth = 0) {
  return PickSegmentedVariant(variants, max_bandwidth);
}

// A WebVTT subtitle segment (RFC 8216 3.5).
inline bool ParseHlsWebVtt(const std::string& text,
                           int64_t* mpegts,
                           std::vector<WebVttCue>* cues) {
  return ParseSegmentedWebVtt(text, mpegts, cues);
}

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_HLS_HLS_PLAYLIST_H_
