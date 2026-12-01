#include "media/factory.h"

#include <atomic>

#include "backends/builtin/cpu_frame_converter.h"
#include "backends/builtin/merging_demuxer.h"
#include "backends/builtin/null_audio_sink.h"
#include "backends/builtin/pcm_audio_decoder.h"
#include "base/time.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>

#include "assembly/probing_demuxer.h"
#include "backends/builtin/pgs_subtitle_decoder.h"
#include "backends/builtin/text_subtitle_decoder.h"
#include "backends/platform/apple/apple_frame_converter.h"
#include "backends/platform/apple/at_audio_decoder.h"
#include "backends/platform/apple/core_audio_sink.h"
#include "backends/platform/apple/vt_video_decoder.h"
#elif defined(__ANDROID__)
#include <android/native_window.h>

#include "assembly/probing_demuxer.h"
#include "backends/builtin/pgs_subtitle_decoder.h"
#include "backends/builtin/text_subtitle_decoder.h"
#include "backends/platform/android/aaudio_sink.h"
#include "backends/platform/android/media_codec_audio_decoder.h"
#include "backends/platform/android/media_codec_video_decoder.h"
#elif defined(_WIN32)
#include <unknwn.h>

#include "assembly/probing_demuxer.h"
#include "backends/builtin/pgs_subtitle_decoder.h"
#include "backends/builtin/text_subtitle_decoder.h"
#include "backends/platform/windows/media_foundation/mf_audio_decoder.h"
#include "backends/platform/windows/media_foundation/mf_video_decoder.h"
#include "backends/platform/windows/wasapi_sink.h"
#elif defined(__linux__)
#include "backends/platform/linux/pulse_audio_sink.h"
#if defined(LYCHEE_WITH_FFMPEG)
#include "assembly/probing_demuxer.h"
#include "backends/platform/ffmpeg/ffmpeg_audio_decoder.h"
#include "backends/platform/ffmpeg/ffmpeg_common.h"
#include "backends/platform/ffmpeg/ffmpeg_demuxer.h"
#include "backends/platform/ffmpeg/ffmpeg_subtitle_decoder.h"
#include "backends/platform/ffmpeg/ffmpeg_video_decoder.h"
#endif
#endif

namespace lychee {

namespace {

std::atomic<bool> g_null_audio_for_testing{false};

std::unique_ptr<Demuxer> CreateInputDemuxer(const std::string& headers) {
#if defined(__APPLE__) || defined(_WIN32) || defined(__ANDROID__)
  return std::make_unique<ProbingDemuxer>(nullptr, headers);
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  // DASH always goes to the own demuxer (DashDemuxer): FFmpeg's dashdec
  // needs libxml2, which tool/build_ffmpeg.sh does not enable, and the
  // own one plays it through the HLS reader's variants and renditions.
  // MPEG-TS and HLS through the own demuxers, which put timestamps that
  // start over (in a file, at HLS discontinuities, across audio
  // renditions) on one timeline, and seek HLS by segment; FFmpeg's
  // passes them on as they are. FFmpegDemuxer opens the URL anew, since
  // it reads through FFmpeg's own protocols on Linux (ffmpeg_demuxer.h).
  return std::make_unique<ProbingDemuxer>(
      [headers =
           headers](std::unique_ptr<DataSource>) -> std::unique_ptr<Demuxer> {
        return std::make_unique<FFmpegDemuxer>(headers);
      },
      headers);
#else
  (void)headers;
  return nullptr;
#endif
}

}  // namespace

std::unique_ptr<Demuxer> CreateDemuxer(const std::string& headers,
                                       const std::vector<std::string>& audio) {
  std::unique_ptr<Demuxer> main = CreateInputDemuxer(headers);
  if (!main || audio.empty()) {
    return main;
  }
  std::vector<std::unique_ptr<Demuxer>> inputs;
  inputs.reserve(audio.size());
  for (size_t i = 0; i < audio.size(); ++i) {
    inputs.push_back(CreateInputDemuxer(headers));
  }
  return std::make_unique<MergingDemuxer>(std::move(main), std::move(inputs),
                                          audio);
}

std::vector<std::unique_ptr<VideoDecoder>> CreateVideoDecoders(
    [[maybe_unused]] bool allow_hardware,
    [[maybe_unused]] uint32_t accepted_storage,
    [[maybe_unused]] const VideoDevice& device,
    [[maybe_unused]] const std::shared_ptr<void>& surface,
    [[maybe_unused]] bool rotate_surface_frames) {
  std::vector<std::unique_ptr<VideoDecoder>> decoders;
#if defined(__ANDROID__)
  auto accepts = [accepted_storage](VideoFrameStorage storage) {
    return (accepted_storage & static_cast<uint32_t>(storage)) != 0;
  };
  // The platform's software decoders are the fallback, also when a hardware
  // codec fails (the emulator's takes no HEVC Main 10).
  if (accepts(VideoFrameStorage::kAndroidSurface)) {
    if (allow_hardware) {
      decoders.push_back(std::make_unique<MediaCodecVideoDecoder>(
          surface, rotate_surface_frames,
          MediaCodecVideoDecoder::Codecs::kHardwareOnly));
    }
    decoders.push_back(std::make_unique<MediaCodecVideoDecoder>(
        surface, rotate_surface_frames,
        MediaCodecVideoDecoder::Codecs::kSoftwareOnly));
  }
#elif defined(__APPLE__)
#if TARGET_OS_OSX
  if (allow_hardware) {
    decoders.push_back(std::make_unique<VTVideoDecoder>(true));
  }
  decoders.push_back(std::make_unique<VTVideoDecoder>(false));
#else
  // iOS lets apps pick neither: VideoToolbox decides.
  decoders.push_back(std::make_unique<VTVideoDecoder>(true));
#endif
#elif defined(_WIN32)
  if (allow_hardware) {
    decoders.push_back(
        std::make_unique<MFVideoDecoder>(accepted_storage, device, true));
  }
  decoders.push_back(
      std::make_unique<MFVideoDecoder>(accepted_storage, device, false));
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  if (allow_hardware) {
    decoders.push_back(
        std::make_unique<FFmpegVideoDecoder>(true, accepted_storage, device));
  }
  decoders.push_back(
      std::make_unique<FFmpegVideoDecoder>(false, accepted_storage));
#endif
  return decoders;
}

bool MakeVideoDevice(int32_t type,
                     [[maybe_unused]] void* handle,
                     [[maybe_unused]] const char* path,
                     VideoDevice* device) {
  *device = VideoDevice();
  switch (static_cast<VideoDevice::Type>(type)) {
    case VideoDevice::Type::kNone:
      return true;
#if defined(_WIN32)
    case VideoDevice::Type::kD3D11Adapter: {
      if (!handle) {
        return false;
      }
      auto* adapter = static_cast<IUnknown*>(handle);
      adapter->AddRef();
      device->type = VideoDevice::Type::kD3D11Adapter;
      device->handle = std::shared_ptr<void>(adapter, [](void* retained) {
        static_cast<IUnknown*>(retained)->Release();
      });
      return true;
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    case VideoDevice::Type::kDrmRenderNode:
      device->type = VideoDevice::Type::kDrmRenderNode;
      device->path = path ? path : "";
      return true;
#endif
    default:
      return false;
  }
}

std::shared_ptr<void> RetainVideoSurface([[maybe_unused]] void* surface) {
#if defined(__ANDROID__)
  if (!surface) {
    return nullptr;
  }
  auto* window = static_cast<ANativeWindow*>(surface);
  ANativeWindow_acquire(window);
  return std::shared_ptr<void>(window, [](void* retained) {
    ANativeWindow_release(static_cast<ANativeWindow*>(retained));
  });
#else
  return nullptr;
#endif
}

std::vector<std::unique_ptr<AudioDecoder>> CreateAudioDecoders() {
  std::vector<std::unique_ptr<AudioDecoder>> decoders;
  decoders.push_back(std::make_unique<PcmAudioDecoder>());
#if defined(__APPLE__)
  decoders.push_back(std::make_unique<ATAudioDecoder>());
#elif defined(__ANDROID__)
  decoders.push_back(std::make_unique<MediaCodecAudioDecoder>());
#elif defined(_WIN32)
  decoders.push_back(std::make_unique<MFAudioDecoder>());
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  decoders.push_back(std::make_unique<FFmpegAudioDecoder>());
#endif
  return decoders;
}

namespace {

// Of several decoders' answers: yes if one says yes, else unknown if one
// cannot tell.
[[maybe_unused]] void Merge(int answer, int* result) {
  if (answer == 1 || (answer == -1 && *result == 0)) {
    *result = answer;
  }
}

}  // namespace

int VideoCodecSupported(VideoCodec codec, [[maybe_unused]] bool hardware) {
  if (codec != VideoCodec::kH264 && codec != VideoCodec::kHEVC) {
    return 0;
  }
  int result = 0;
#if defined(__APPLE__)
  // Apple's software decoder takes both where hardware lacks one (on iOS
  // VideoToolbox chooses, CreateVideoDecoders()).
  Merge(hardware ? (VTVideoDecoder::HardwareDecodes(codec) ? 1 : 0) : 1,
        &result);
#elif defined(__ANDROID__)
  // MediaCodec lists its codecs only through Java (MediaCodecList).
  Merge(-1, &result);
#elif defined(_WIN32)
  // Whether a GPU decodes it depends on the adapter and the stream's
  // profile, found only when one opens.
  Merge(hardware ? -1 : (MFVideoDecoder::CanDecode(codec) ? 1 : 0), &result);
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  // FFmpeg's hardware decoding (VAAPI) is found only by opening a device.
  if (FFmpegDecodes(codec)) {
    Merge(hardware ? -1 : 1, &result);
  }
#endif
  return result;
}

int AudioCodecSupported(AudioCodec codec) {
  if (codec != AudioCodec::kAAC && codec != AudioCodec::kALAC) {
    return 0;
  }
  int result = 0;
#if defined(__APPLE__)
  // AudioToolbox has both.
  Merge(1, &result);
#elif defined(__ANDROID__)
  // Android requires an AAC decoder; ALAC is up to the device.
  Merge(codec == AudioCodec::kAAC ? 1 : -1, &result);
#elif defined(_WIN32)
  Merge(MFAudioDecoder::CanDecode(codec) ? 1 : 0, &result);
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  Merge(FFmpegDecodes(codec) ? 1 : 0, &result);
#endif
  return result;
}

std::unique_ptr<SubtitleDecoder> CreateSubtitleDecoder(
    [[maybe_unused]] const SubtitleConfig& config) {
#if defined(__APPLE__) || defined(_WIN32) || defined(__ANDROID__)
  if (!config.normalized && config.codec_name == "hdmv_pgs_subtitle") {
    return std::make_unique<PgsSubtitleDecoder>();
  }
  return std::make_unique<TextSubtitleDecoder>();
#elif defined(__linux__) && defined(LYCHEE_WITH_FFMPEG)
  return std::make_unique<FFmpegSubtitleDecoder>();
#else
  return nullptr;
#endif
}

std::unique_ptr<AudioSink> CreateAudioSink() {
  if (IsVirtualTime() || g_null_audio_for_testing.load()) {
    return std::make_unique<NullAudioSink>();
  }
#if defined(__APPLE__)
  return std::make_unique<CoreAudioSink>();
#elif defined(__ANDROID__)
  return std::make_unique<AAudioSink>();
#elif defined(_WIN32)
  return std::make_unique<WasapiSink>();
#elif defined(__linux__)
  return std::make_unique<PulseAudioSink>();
#else
  return nullptr;
#endif
}

void UseNullAudioSinkForTesting() {
  g_null_audio_for_testing = true;
}

std::unique_ptr<FrameConverter> CreateFrameConverter() {
#if defined(__APPLE__)
  return std::make_unique<AppleFrameConverter>();
#else
  return std::make_unique<CpuFrameConverter>();
#endif
}

std::unique_ptr<DataSource> OpenInput(const std::string& url,
                                      std::string* error,
                                      const std::string& headers) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(LYCHEE_WITH_FFMPEG)
  (void)url;
  (void)headers;
  *error = "no file or http reader in this build";
  return nullptr;
#else
  return OpenDataSource(url, error, headers);
#endif
}

}  // namespace lychee
