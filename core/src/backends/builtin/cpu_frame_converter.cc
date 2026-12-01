#include "backends/builtin/cpu_frame_converter.h"

#include <cstdint>

namespace lychee {

namespace {

bool IsCpu(VideoFrameStorage storage) {
  return storage == VideoFrameStorage::kCpuBgra ||
         storage == VideoFrameStorage::kCpuRgba;
}

}  // namespace

std::shared_ptr<VideoFrame> CpuFrameConverter::Convert(
    const std::shared_ptr<VideoFrame>& frame,
    uint32_t accepted) {
  if (accepted & static_cast<uint32_t>(frame->storage)) {
    return frame;
  }
  if (!IsCpu(frame->storage)) {
    return nullptr;
  }
  const VideoFrameStorage target = frame->storage == VideoFrameStorage::kCpuBgra
                                       ? VideoFrameStorage::kCpuRgba
                                       : VideoFrameStorage::kCpuBgra;
  if (!(accepted & static_cast<uint32_t>(target))) {
    return nullptr;
  }
  const int stride = frame->width * 4;
  std::shared_ptr<uint8_t> pixels =
      pool_.Get(static_cast<size_t>(stride) * frame->height);
  if (!pixels) {
    return nullptr;
  }
  for (int y = 0; y < frame->height; ++y) {
    const uint8_t* source =
        frame->data + static_cast<size_t>(y) * frame->stride;
    uint8_t* destination = pixels.get() + static_cast<size_t>(y) * stride;
    // A pixel at a time without per-pixel memcpy calls, so unoptimized Debug
    // and ThreadSanitizer builds stay fast.
    const bool aligned = (reinterpret_cast<uintptr_t>(source) & 3) == 0 &&
                         (reinterpret_cast<uintptr_t>(destination) & 3) == 0;
    if (aligned) {
      const auto* src32 = reinterpret_cast<const uint32_t*>(source);
      auto* dst32 = reinterpret_cast<uint32_t*>(destination);
      for (int x = 0; x < frame->width; ++x) {
        const uint32_t pixel = src32[x];
        dst32[x] = (pixel & 0xff00ff00u) | ((pixel & 0xffu) << 16) |
                   ((pixel >> 16) & 0xffu);
      }
    } else {
      for (int x = 0; x < frame->width; ++x) {
        destination[0] = source[2];
        destination[1] = source[1];
        destination[2] = source[0];
        destination[3] = source[3];
        source += 4;
        destination += 4;
      }
    }
  }
  auto result = std::make_shared<VideoFrame>(*frame);
  result->storage = target;
  result->data = pixels.get();
  result->stride = stride;
  result->owner = std::move(pixels);
  return result;
}

}  // namespace lychee
