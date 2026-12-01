#include "media/util/sidx.h"

#include <algorithm>
#include <cstdint>

namespace lychee {

namespace {

constexpr int64_t kMaxTicks = int64_t{1} << 53;

uint32_t ReadU32(const uint8_t* data) {
  return (uint32_t{data[0]} << 24) | (uint32_t{data[1]} << 16) |
         (uint32_t{data[2]} << 8) | uint32_t{data[3]};
}

uint64_t ReadU64(const uint8_t* data) {
  return (uint64_t{ReadU32(data)} << 32) | ReadU32(data + 4);
}

int64_t ClampTicks(int64_t ticks) {
  return std::clamp<int64_t>(ticks, -kMaxTicks, kMaxTicks);
}

}  // namespace

bool ParseSidxBox(const uint8_t* data,
                  size_t size,
                  int64_t box_offset,
                  SidxBox* out) {
  out->entries.clear();
  if (size < 8 || data[4] != 's' || data[5] != 'i' || data[6] != 'd' ||
      data[7] != 'x') {
    return false;
  }
  uint64_t box_size = ReadU32(data);
  size_t header = 8;
  if (box_size == 1) {
    if (size < 16) {
      return false;
    }
    box_size = ReadU64(data + 8);
    header = 16;
  }
  if (box_size < header || box_size > (uint64_t{1} << 40)) {
    return false;
  }
  return ParseSidxPayload(data + header, size - header,
                          box_offset + static_cast<int64_t>(box_size), out);
}

bool ParseSidxPayload(const uint8_t* payload,
                      size_t size,
                      int64_t box_end_offset,
                      SidxBox* out) {
  out->entries.clear();
  if (size < 12) {
    return false;
  }
  const uint8_t version = payload[0];
  size_t at = 4;  // Version and flags.
  out->reference_id = ReadU32(payload + at);
  at += 4;
  out->timescale = ReadU32(payload + at);
  at += 4;
  int64_t time;
  if (version == 0) {
    if (size < at + 8) {
      return false;
    }
    time = static_cast<int64_t>(ReadU32(payload + at));
    out->first_offset = ReadU32(payload + at + 4);
    at += 8;
  } else {
    if (size < at + 16) {
      return false;
    }
    time = static_cast<int64_t>(ReadU64(payload + at));
    out->first_offset = ReadU64(payload + at + 8);
    at += 16;
  }
  if (size < at + 4 || out->timescale <= 0 ||
      out->first_offset > (uint64_t{1} << 50)) {
    return false;
  }
  const uint16_t count =
      static_cast<uint16_t>((payload[at + 2] << 8) | payload[at + 3]);
  at += 4;
  if (count == 0 || size < at + size_t{count} * 12) {
    return false;
  }
  int64_t position = box_end_offset + static_cast<int64_t>(out->first_offset);
  time = ClampTicks(time);
  out->entries.reserve(count);
  for (uint16_t i = 0; i < count; ++i, at += 12) {
    const uint32_t reference = ReadU32(payload + at);
    if (reference & 0x80000000u) {
      // Another sidx: hierarchical indexes are not read.
      out->entries.clear();
      return false;
    }
    SidxEntry entry;
    entry.offset = position;
    entry.size = reference & 0x7fffffffu;
    entry.pts_ticks = time;
    entry.duration_ticks = ReadU32(payload + at + 4);
    position += entry.size;
    time = ClampTicks(time + entry.duration_ticks);
    out->entries.push_back(entry);
  }
  out->end_offset = position;
  return true;
}

}  // namespace lychee
