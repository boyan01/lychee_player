#ifndef LYCHEE_BACKENDS_BUILTIN_CPU_FRAME_CONVERTER_H_
#define LYCHEE_BACKENDS_BUILTIN_CPU_FRAME_CONVERTER_H_

#include "media/frame_converter.h"
#include "media/util/buffer_pool.h"

namespace lychee {

// Converts between the CPU frame types (BGRA and RGBA) by swapping the red
// and blue channels. The converter on platforms without a native one, and
// the last step of the others.
class CpuFrameConverter : public FrameConverter {
 public:
  std::shared_ptr<VideoFrame> Convert(const std::shared_ptr<VideoFrame>& frame,
                                      uint32_t accepted) override;

 private:
  BufferPool pool_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_BUILTIN_CPU_FRAME_CONVERTER_H_
