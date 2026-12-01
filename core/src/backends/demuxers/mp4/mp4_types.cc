#include "backends/demuxers/mp4/mp4_types.h"

#include <algorithm>
#include <climits>

#include "base/time.h"

namespace lychee {

namespace mp4 {

std::vector<Box> Children(const uint8_t* data, size_t size) {
  std::vector<Box> boxes;
  Reader reader(data, size);
  while (reader.remaining() >= 8) {
    Box box;
    box.start = reader.current();
    uint64_t box_size = reader.U32();
    box.type = reader.U32();
    size_t header = 8;
    if (box_size == 1) {
      box_size = reader.U64();
      header = 16;
    } else if (box_size == 0) {
      box_size = reader.remaining() + 8;
    }
    if (!reader.ok() || box_size < header ||
        box_size - header > reader.remaining()) {
      break;
    }
    box.payload = reader.current();
    box.size = box_size;
    box.payload_size = box_size - header;
    reader.Skip(box.payload_size);
    boxes.push_back(box);
  }
  return boxes;
}

std::optional<Box> Find(const std::vector<Box>& boxes, uint32_t type) {
  for (const Box& box : boxes) {
    if (box.type == type) {
      return box;
    }
  }
  return std::nullopt;
}

int64_t Rescale(int64_t ticks, int64_t timescale) {
  if (timescale <= 0) {
    return 0;
  }
  constexpr int64_t kMaxSeconds = int64_t{1} << 33;
  return std::clamp(ticks / timescale, -kMaxSeconds, kMaxSeconds) *
             kMicrosPerSecond +
         ticks % timescale * kMicrosPerSecond / timescale;
}

int64_t ToTicks(int64_t micros, int64_t timescale) {
  constexpr int64_t kMax = (int64_t{1} << 21) * kMicrosPerSecond;
  micros = std::clamp(micros, -kMax, kMax);
  return micros / kMicrosPerSecond * timescale +
         micros % kMicrosPerSecond * timescale / kMicrosPerSecond;
}

std::string FourCCName(uint32_t type) {
  std::string name;
  for (int shift = 24; shift >= 0; shift -= 8) {
    char c = static_cast<char>((type >> shift) & 0xff);
    name.push_back(c == ' ' ? '_' : c);
  }
  return name;
}

Sample MakeSample(const Track& track,
                  uint64_t offset,
                  uint32_t size,
                  bool sync,
                  int64_t dts,
                  int64_t composition,
                  int64_t duration) {
  Sample sample{};
  sample.offset = offset;
  sample.size = std::min<uint32_t>(size, INT32_MAX);
  sample.sync = sync;
  const int64_t pts =
      Rescale(dts + composition - track.media_time, track.timescale) +
      track.empty;
  sample.dts =
      Rescale(dts - track.dts_shift - track.media_time, track.timescale) +
      track.empty;
  sample.pts_offset = static_cast<int32_t>(
      std::clamp<int64_t>(pts - sample.dts, INT32_MIN, INT32_MAX));
  sample.duration = Rescale(duration, track.timescale);
  return sample;
}

bool ParseSubsamples(const uint8_t* data,
                     size_t size,
                     Track* track,
                     size_t first) {
  if (track->subtitle_format != "stpp") return true;
  for (const Box& box : Children(data, size)) {
    if (box.type != FourCC("subs")) continue;
    Reader reader(box.payload, box.payload_size);
    const int version = reader.U8();
    const uint32_t flags = static_cast<uint32_t>(reader.Bits(3));
    const uint32_t entries = reader.U32();
    if (version > 1 || flags != 0 || entries > track->samples.size() - first)
      return false;
    size_t sample = first;
    for (uint32_t i = 0; i < entries; ++i) {
      const uint32_t delta = reader.U32();
      const uint16_t count = reader.U16();
      if (!reader.ok() || delta == 0 || count > 65 ||
          delta > track->samples.size() - sample)
        return false;
      sample += delta;
      const Sample& target = track->samples[sample - 1];
      std::vector<uint32_t> sizes;
      uint64_t total = 0;
      for (uint16_t j = 0; j < count; ++j) {
        const uint32_t bytes = version == 1 ? reader.U32() : reader.U16();
        reader.Skip(6);
        if (!reader.ok() || bytes == 0 || bytes > target.size - total)
          return false;
        total += bytes;
        sizes.push_back(bytes);
      }
      if (count > 0) {
        if (total != target.size) return false;
        track->subsamples[target.offset] = std::move(sizes);
      }
    }
    if (!reader.ok() || reader.remaining() != 0) return false;
  }
  return true;
}

LoadResult ReadFully(const IoContext& io,
                     int64_t offset,
                     uint8_t* data,
                     size_t size) {
  size_t filled = 0;
  while (filled < size) {
    int64_t n = io.source->Read(offset + static_cast<int64_t>(filled),
                                data + filled, size - filled);
    if (n < 0) {
      if (io.Stopped() || io.source->interrupted()) {
        return LoadResult::kAborted;
      }
      *io.error = io.source->error();
      return LoadResult::kError;
    }
    if (n == 0) {
      return LoadResult::kEnd;
    }
    filled += static_cast<size_t>(n);
    *io.read_end = offset + static_cast<int64_t>(filled);
  }
  return LoadResult::kLoaded;
}

LoadResult ReadBoxHeader(const IoContext& io,
                         int64_t offset,
                         uint32_t* type,
                         uint64_t* size,
                         uint64_t* header) {
  if (offset < 0 || (io.file_size > 0 && offset >= io.file_size)) {
    return LoadResult::kEnd;
  }
  uint8_t bytes[16];
  LoadResult result = ReadFully(io, offset, bytes, 8);
  if (result != LoadResult::kLoaded) return result;
  Reader reader(bytes, 8);
  *size = reader.U32();
  *type = reader.U32();
  *header = 8;
  if (*size == 1) {
    result = ReadFully(io, offset + 8, bytes + 8, 8);
    if (result != LoadResult::kLoaded) return result;
    Reader extended(bytes + 8, 8);
    *size = extended.U64();
    *header = 16;
  } else if (*size == 0) {
    if (io.file_size <= 0) {
      return LoadResult::kEnd;
    }
    *size = static_cast<uint64_t>(io.file_size - offset);
  }
  if (!reader.ok()) {
    return LoadResult::kEnd;
  }
  if (*size < *header || *size > static_cast<uint64_t>(INT64_MAX - offset)) {
    *io.error = "malformed MP4 box";
    return LoadResult::kError;
  }
  return LoadResult::kLoaded;
}

}  // namespace mp4

}  // namespace lychee
