#ifndef LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_TYPES_H_
#define LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_TYPES_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "media/data_source.h"
#include "media/stream_info.h"
#include "media/util/annexb.h"

namespace lychee {

namespace mp4 {

// Samples in all tracks: 77 hours of 60 fps video.
inline constexpr size_t kMaxSamples = 1 << 24;
// One sample: an 8K intra frame is a few MB.
inline constexpr uint32_t kMaxSampleSize = 64 << 20;
// A moof box lists one fragment's samples.
inline constexpr uint64_t kMaxMoofSize = 32 << 20;
// Samples in one moof, and default-only samples without a trun table.
inline constexpr size_t kMaxFragmentSamples = 1 << 21;
inline constexpr size_t kMaxDefaultSamples = 1 << 16;
// mfra and sidx boxes: some bytes per fragment.
inline constexpr uint64_t kMaxIndexSize = 16 << 20;
// Decode times in ticks and edit offsets stay below 2^53 to avoid overflow.
inline constexpr int64_t kMaxTicks = int64_t{1} << 53;

constexpr uint32_t FourCC(const char (&code)[5]) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(code[0])) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(code[1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(code[2])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(code[3]));
}

inline int64_t ClampTicks(int64_t ticks) {
  return ticks < -kMaxTicks ? -kMaxTicks
                            : (ticks > kMaxTicks ? kMaxTicks : ticks);
}

// Big-endian reader with bounds checks: reads past the end yield zeros and
// clear ok().
class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  bool ok() const { return ok_; }
  size_t position() const { return position_; }
  size_t remaining() const { return size_ - position_; }
  const uint8_t* current() const { return data_ + position_; }

  uint64_t Bits(int bytes) {
    if (remaining() < static_cast<size_t>(bytes)) {
      ok_ = false;
      position_ = size_;
      return 0;
    }
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) {
      value = (value << 8) | data_[position_++];
    }
    return value;
  }
  uint8_t U8() { return static_cast<uint8_t>(Bits(1)); }
  uint16_t U16() { return static_cast<uint16_t>(Bits(2)); }
  uint32_t U32() { return static_cast<uint32_t>(Bits(4)); }
  uint64_t U64() { return Bits(8); }
  void Skip(size_t bytes) {
    if (remaining() < bytes) {
      ok_ = false;
      position_ = size_;
    } else {
      position_ += bytes;
    }
  }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t position_ = 0;
  bool ok_ = true;
};

struct Box {
  uint32_t type = 0;
  const uint8_t* start = nullptr;
  const uint8_t* payload = nullptr;
  size_t size = 0;
  size_t payload_size = 0;
};

// 32 bytes: a film's sample tables hold millions.
struct Sample {
  uint64_t offset;
  int64_t dts;
  int64_t duration;
  int32_t pts_offset;
  uint32_t size : 31;
  uint32_t sync : 1;

  int64_t pts() const { return dts + pts_offset; }
};

struct Track {
  std::vector<Sample> samples;
  size_t next = 0;
  std::vector<uint32_t> keyframes;
  bool all_sync = true;
  AnnexBConverter nal;
  bool classify = false;
  bool sync_wrong = false;
  std::vector<uint8_t> run;
  uint64_t run_offset = 0;
  bool enabled = true;
  MediaType type = MediaType::kUnknown;
  std::string subtitle_format;
  std::map<uint64_t, std::vector<uint32_t>> subsamples;
  std::map<uint64_t, std::vector<uint32_t>> moov_subsamples;
  uint32_t id = 0;
  int64_t timescale = 1;
  int64_t media_time = 0;
  int64_t empty = 0;
  int64_t dts_shift = 0;
  uint32_t default_duration = 0;
  uint32_t default_size = 0;
  uint32_t default_flags = 0;
  std::vector<Sample> moov_samples;
  int64_t moov_decode_time = 0;
  int64_t decode_time = 0;
  int64_t skip_before = kNoTimestamp;
};

enum class LoadResult { kLoaded, kEnd, kError, kAborted };

struct IoContext {
  DataSource* source = nullptr;
  int64_t file_size = -1;
  const std::atomic<bool>& aborted;
  const std::atomic<bool>& interrupted;
  int64_t* read_end = nullptr;
  std::string* error = nullptr;

  bool Stopped() const { return aborted.load() || interrupted.load(); }
};

std::vector<Box> Children(const uint8_t* data, size_t size);
std::optional<Box> Find(const std::vector<Box>& boxes, uint32_t type);
int64_t Rescale(int64_t ticks, int64_t timescale);
int64_t ToTicks(int64_t micros, int64_t timescale);
std::string FourCCName(uint32_t type);

Sample MakeSample(const Track& track,
                  uint64_t offset,
                  uint32_t size,
                  bool sync,
                  int64_t dts,
                  int64_t composition,
                  int64_t duration);

bool ParseSubsamples(const uint8_t* data,
                     size_t size,
                     Track* track,
                     size_t first);

LoadResult ReadFully(const IoContext& io,
                     int64_t offset,
                     uint8_t* data,
                     size_t size);
LoadResult ReadBoxHeader(const IoContext& io,
                         int64_t offset,
                         uint32_t* type,
                         uint64_t* size,
                         uint64_t* header);

}  // namespace mp4

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_DEMUXERS_MP4_MP4_TYPES_H_
