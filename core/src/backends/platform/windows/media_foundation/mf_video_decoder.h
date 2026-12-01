#ifndef LYCHEE_BACKENDS_PLATFORM_WINDOWS_MEDIA_FOUNDATION_MF_VIDEO_DECODER_H_
#define LYCHEE_BACKENDS_PLATFORM_WINDOWS_MEDIA_FOUNDATION_MF_VIDEO_DECODER_H_

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "backends/platform/windows/d3d11_video_processor.h"
#include "backends/platform/windows/media_foundation/mf_common.h"
#include "media/util/annexb.h"
#include "media/video_decoder.h"
#include "media/video_device.h"

namespace lychee {

// H.264, HEVC, VP9 and AV1 through Windows' decoder MFTs on a D3D11 device of
// their own, on the caller's adapter: Microsoft's H.264 decoder, and the
// Store's HEVC, VP9 and AV1 extensions where installed. Frames leave as
// shared BGRA textures (D3D11VideoProcessor), or downloaded when the caller
// takes no textures or gave no adapter. With |hardware| a stream the GPU
// cannot decode fails at its first frame, and the next decoder takes over.
// Without it the MFT decodes on the CPU into memory where the GPU lacks the
// codec; the frames are uploaded and converted as decoded ones are, on the
// adapter's GPU or WARP, so colors and HDR come out the same.
//
// Ported from flutter-airplay's native/backends/windows/windows_video.cpp.
class MFVideoDecoder : public VideoDecoder {
 public:
  MFVideoDecoder(uint32_t accepted_storage, VideoDevice device, bool hardware);
  ~MFVideoDecoder() override;

  // Windows has a decoder for |codec| (HEVC, VP9 and AV1 with their Store
  // extensions). It creates one: not for every frame.
  static bool CanDecode(VideoCodec codec);

  const char* name() const override { return "mediafoundation"; }
  bool is_hardware() const override { return hardware_; }
  bool Initialize(const VideoConfig& config, std::string* error) override;
  bool Decode(const EncodedPacket& packet,
              const OutputCallback& output) override;
  void Flush() override;

 private:
  bool CreateDevice(std::string* error);
  // Picks NV12 or P010 output, and reads its size and colors.
  bool SetOutputType();
  // Hands out decoded frames until the decoder wants input. False on
  // errors.
  bool Drain(const OutputCallback& output);
  std::shared_ptr<VideoFrame> CreateFrame(IMFSample* sample);
  // Converts a software decoder's CPU sample directly to kCpuBgra or kCpuRgba
  // without routing through D3D11 (needed on WARP/headless hosts and faster
  // on CPU).
  std::shared_ptr<VideoFrame> ConvertCpu(IMFSample* sample);
  // Copies a software decoder's output into |upload_|.
  bool Upload(IMFSample* sample);
  bool DeviceLost();

  struct CpuPixelPool;

  const VideoDevice device_;
  const bool hardware_;
  // Frames go out as textures only if someone can open them.
  const bool output_textures_;
  const bool output_hdr_;
  const bool output_rgba_;
  VideoConfig config_;
  AnnexBConverter converter_;
  Microsoft::WRL::ComPtr<ID3D11Device> d3d11_device_;
  Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> device_manager_;
  Microsoft::WRL::ComPtr<IMFTransform> decoder_;
  D3D11VideoProcessor processor_;
  std::shared_ptr<CpuPixelPool> cpu_pixels_;
  // Software decoding: what the decoder's output is copied into.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> upload_;
  // Software decoding: the sample the decoder writes into, reused while
  // it is large enough.
  Microsoft::WRL::ComPtr<IMFSample> output_sample_;
  DWORD output_size_ = 0;
  // The output type's format, coded size and picture (its display
  // aperture), color space, and whether the decoder allocates its output
  // samples, as it does on D3D11.
  DXGI_FORMAT format_ = DXGI_FORMAT_NV12;
  int coded_width_ = 0;
  int coded_height_ = 0;
  int width_ = 0;
  int height_ = 0;
  DXGI_COLOR_SPACE_TYPE color_space_ =
      DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
  bool provides_samples_ = false;
  bool logged_output_ = false;
  int consecutive_errors_ = 0;
  // The decoder has had no parameter sets since it started or flushed.
  bool needs_parameter_sets_ = true;
  std::vector<uint8_t> annexb_;
};

}  // namespace lychee

#endif  // LYCHEE_BACKENDS_PLATFORM_WINDOWS_MEDIA_FOUNDATION_MF_VIDEO_DECODER_H_
