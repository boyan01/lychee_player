#ifndef LYCHEE_MEDIA_SURFACE_FRAME_READER_H_
#define LYCHEE_MEDIA_SURFACE_FRAME_READER_H_

#include <memory>

#include "media/stream_info.h"
#include "media/video_frame.h"

namespace lychee {

// Reads kAndroidSurface frames back into memory, for the thumbnailer:
// MediaCodec decodes only into a window, here an ImageReader's in
// YUV_420_888, which Android's implementation converts to kCpuRgba.
class SurfaceFrameReader {
 public:
  virtual ~SurfaceFrameReader() = default;

  // The ANativeWindow for the decoder, retained as RetainVideoSurface()
  // does.
  virtual std::shared_ptr<void> surface() const = 0;

  // Renders |frame| into the window and returns its picture as kCpuRgba,
  // in |config|'s colors; null if none arrives within a second.
  virtual std::shared_ptr<VideoFrame> Read(const VideoFrame& frame,
                                           const VideoConfig& config) = 0;
};

// Creates a reader for |width| x |height|, or null if creation fails or on
// platforms without surface-only decoders.
#if defined(__ANDROID__)
std::shared_ptr<SurfaceFrameReader> CreateSurfaceFrameReader(int width,
                                                             int height);
#else
inline std::shared_ptr<SurfaceFrameReader> CreateSurfaceFrameReader(int, int) {
  return nullptr;
}
#endif

}  // namespace lychee

#endif  // LYCHEE_MEDIA_SURFACE_FRAME_READER_H_
