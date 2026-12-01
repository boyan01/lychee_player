#ifndef LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_PLAYLIST_H_
#define LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_PLAYLIST_H_

#include <cstdint>
#include <string>
#include <vector>

#include "media/stream_info.h"

namespace lychee {

// A variant stream of an adaptive playlist or manifest.
struct MediaVariant {
  std::string url;
  int64_t bandwidth = 0;
  int width = 0;
  int height = 0;
  // FRAME-RATE, or 0.
  double frame_rate = 0;
  std::string codecs;
  // The GROUP-ID of its audio renditions, or empty.
  std::string audio;
  // ... and of its subtitle renditions.
  std::string subtitles;
};

// An alternative rendition (e.g. EXT-X-MEDIA or DASH AdaptationSet).
struct MediaRendition {
  enum class Type { kAudio, kVideo, kSubtitles, kOther };
  Type type = Type::kOther;
  std::string group;
  std::string name;
  std::string language;
  bool is_default = false;
  // FORCED=YES (subtitles).
  bool forced = false;
  // From CHARACTERISTICS / Role.
  TrackRole role = TrackRole::kMain;
  // Its media playlist; empty if the variant's own segments carry it.
  std::string url;
};

// Encryption parameters as applied to a segment or initialization section.
struct SegmentKey {
  enum class Method { kNone, kAes128, kOther };
  Method method = Method::kNone;
  std::string url;
  // Explicit IV; without one, AES-128 uses the media sequence number.
  bool has_iv = false;
  uint8_t iv[16] = {};
};

// Media Initialization Section (e.g. EXT-X-MAP or DASH Initialization).
struct SegmentMap {
  std::string url;
  // Byte range within |url|, or -1 for the whole resource.
  int64_t offset = -1;
  int64_t length = -1;
  // Key applying to the map itself.
  SegmentKey key;
};

// Computes the AES-128 IV: |key|'s explicit IV, or big-endian |sequence|.
void SegmentIv(const SegmentKey& key, int64_t sequence, uint8_t iv[16]);

// A single media segment, with URL resolved.
struct MediaSegment {
  std::string url;
  // Microseconds.
  int64_t duration = 0;
  int64_t sequence = 0;
  // Discontinuity epoch: segments with the same number share one timeline.
  int64_t discontinuity = 0;
  // Byte range within |url|, or -1 for the whole resource.
  int64_t offset = -1;
  int64_t length = -1;
  SegmentKey key;
  // True when fragmented MP4 segments carry |map| as initialization section.
  bool initialization = false;
  SegmentMap map;
};

// A master or media playlist shared by segmented backends (HLS, DASH).
struct MediaPlaylist {
  // A master playlist has variants and no segments.
  bool master = false;
  std::vector<MediaVariant> variants;
  std::vector<MediaRendition> renditions;

  int64_t target_duration = 0;  // Microseconds.
  int64_t media_sequence = 0;
  bool ended = false;
  bool event = false;
  std::vector<MediaSegment> segments;
};

// Whether this build decodes every codec in a comma-separated CODECS list
// (H.264, HEVC, AAC); true when empty.
bool SegmentedCodecsDecodable(const std::string& codecs);

// Selects the variant to play: the highest bandwidth among decodable ones
// (larger picture on a tie), capped at |max_bandwidth| when > 0 (or lowest if
// all exceed it). Returns -1 if none is decodable.
int PickSegmentedVariant(const std::vector<MediaVariant>& variants,
                         int64_t max_bandwidth = 0);

// A cue of a WebVTT segment; microseconds relative to the segment's MPEG-2
// timestamp.
struct WebVttCue {
  int64_t start = 0;
  int64_t end = 0;
  std::string text;
};

// Parses a WebVTT subtitle segment: extracts cues and the 90 kHz MPEG-2
// timestamp mapped from LOCAL by X-TIMESTAMP-MAP (or 0 if absent). False if
// |text| is not WebVTT.
bool ParseSegmentedWebVtt(const std::string& text,
                          int64_t* mpegts,
                          std::vector<WebVttCue>* cues);

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_SEGMENTED_SEGMENTED_PLAYLIST_H_
