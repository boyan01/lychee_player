#define LOG_TAG "mediacodec"

#include "backends/platform/android/media_codec_video_decoder.h"

#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <media/NdkMediaFormat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <string>

#include "backends/platform/android/media_codec_name.h"
#include "base/log.h"
#include "media/util/elementary_stream.h"

namespace lychee {

namespace {

// Polling step while waiting for codec buffers.
constexpr int64_t kDequeueTimeoutUs = 10000;
// Waiting for the frames that follow end of stream.
constexpr int64_t kEndOfStreamTimeoutUs = 3 * kMicrosPerSecond;
// A codec takes input buffers back only as it outputs frames, so this many
// packets without a frame means it drops them: Android's software HEVC
// decoder does with Main 10 it cannot decode, without an error.
constexpr int kMaxInputsWithoutOutput = 64;
// Waiting at a size change for the frames of the old codec to be shown.
constexpr int64_t kRestartTimeoutUs = kMicrosPerSecond;

// Hardware codecs started in this process and not deleted yet.
std::atomic<int> hardware_codecs{0};

// A test hook, not API: `adb shell setprop debug.lychee.max_hw_video_codecs
// N` makes hardware codecs fail to start while N are open, as on devices
// with fewer decoder instances than the emulator's four. 0 or unset: no
// limit.
int MaxHardwareCodecs() {
  char value[PROP_VALUE_MAX] = {};
  const int length =
      __system_property_get("debug.lychee.max_hw_video_codecs", value);
  int limit = 0;
  const auto parsed = std::from_chars(value, value + length, limit);
  return parsed.ec == std::errc() && parsed.ptr == value + length && limit > 0
             ? limit
             : 0;
}

// One output buffer, owned by the frame that shows it.
class OutputBuffer {
 public:
  OutputBuffer(std::shared_ptr<MediaCodecVideoDecoder::Codec> codec,
               size_t index)
      : codec_(std::move(codec)), index_(index) {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    epoch_ = codec_->epoch;
    codec_->outstanding++;
  }
  ~OutputBuffer() { Release(false, 0); }

  // |time_ns| in the System.nanoTime() timebase (CLOCK_MONOTONIC).
  void Release(bool render, int64_t time_ns) {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    if (released_) {
      return;
    }
    released_ = true;
    if (!codec_->codec || epoch_ != codec_->epoch) {
      return;
    }
    codec_->outstanding--;
    media_status_t status =
        render ? AMediaCodec_releaseOutputBufferAtTime(codec_->codec, index_,
                                                       time_ns)
               : AMediaCodec_releaseOutputBuffer(codec_->codec, index_, false);
    if (status != AMEDIA_OK) {
      LOGW("releasing output buffer %zu failed: %d", index_, status);
      if (render) codec_->output_failed = true;
    }
  }

 private:
  const std::shared_ptr<MediaCodecVideoDecoder::Codec> codec_;
  const size_t index_;
  uint64_t epoch_ = 0;
  bool released_ = false;
};

// The platform's software decoders (Codecs says when they are wanted).
bool IsSoftwareCodec(const std::string& name) {
  return name.rfind("OMX.google.", 0) == 0 || name.rfind("c2.android.", 0) == 0;
}

// The visible size from an output format, crop applied.
void VisibleSize(AMediaFormat* format, int* width, int* height) {
  int32_t w = 0;
  int32_t h = 0;
  if (!AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &w) ||
      !AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &h)) {
    return;
  }
  using GetRect = bool (*)(AMediaFormat*, const char*, int32_t*, int32_t*,
                           int32_t*, int32_t*);
  static auto get_rect =
      reinterpret_cast<GetRect>(dlsym(RTLD_DEFAULT, "AMediaFormat_getRect"));
  int32_t left = 0;
  int32_t top = 0;
  int32_t right = 0;
  int32_t bottom = 0;
  if (get_rect && get_rect(format, "crop", &left, &top, &right, &bottom)) {
    w = right - left + 1;
    h = bottom - top + 1;
  } else {
    if (AMediaFormat_getInt32(format, "crop-left", &left) &&
        AMediaFormat_getInt32(format, "crop-right", &right)) {
      w = right - left + 1;
    }
    if (AMediaFormat_getInt32(format, "crop-top", &top) &&
        AMediaFormat_getInt32(format, "crop-bottom", &bottom)) {
      h = bottom - top + 1;
    }
  }
  *width = w;
  *height = h;
}

// The parameter sets |annexb| carries, each without its start code.
std::vector<std::vector<uint8_t>> InBandParameterSets(
    const std::vector<uint8_t>& annexb,
    const AnnexBConverter& converter) {
  std::vector<std::vector<uint8_t>> sets;
  // Each NAL unit runs from after a start code to the next one, without
  // the zeros before it.
  auto take = [&](size_t begin, size_t end) {
    while (end > begin && annexb[end - 1] == 0) {
      --end;
    }
    if (end == begin) {
      return;
    }
    std::vector<uint8_t> nal(annexb.begin() + begin, annexb.begin() + end);
    const int type = converter.NalType(nal);
    if (converter.hevc() ? type >= 32 && type <= 34 : type == 7 || type == 8) {
      sets.push_back(std::move(nal));
    }
  };
  size_t begin = annexb.size();
  for (size_t i = 2; i < annexb.size(); ++i) {
    if (annexb[i] == 1 && annexb[i - 1] == 0 && annexb[i - 2] == 0) {
      if (begin < i) {
        take(begin, i);
      }
      begin = i + 1;
    }
  }
  if (begin < annexb.size()) {
    take(begin, annexb.size());
  }
  return sets;
}

// A test hook, not API: `adb shell setprop debug.lychee.hold_surface_images
// N` makes the placeholder keep the last N images, as Flutter's
// ImageReaderSurfaceProducer keeps up to five, so lychee_cli shows what a
// consumer that holds buffers does to the codec. 0 or unset: none.
int HeldSurfaceImages() {
  char value[PROP_VALUE_MAX] = {};
  const int length =
      __system_property_get("debug.lychee.hold_surface_images", value);
  int count = 0;
  const auto parsed = std::from_chars(value, value + length, count);
  return parsed.ec == std::errc() && parsed.ptr == value + length && count > 0
             ? std::min(count, 16)
             : 0;
}

void DiscardImages(void* context, AImageReader* reader) {
  auto* held = static_cast<std::deque<AImage*>*>(context);
  AImage* image = nullptr;
  while (AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK) {
    held->push_back(image);
    while (held->size() > static_cast<size_t>(HeldSurfaceImages())) {
      AImage_delete(held->front());
      held->pop_front();
    }
  }
}

}  // namespace

MediaCodecVideoDecoder::MediaCodecVideoDecoder(std::shared_ptr<void> surface,
                                               bool rotate,
                                               Codecs codecs)
    : codecs_(codecs), surface_(std::move(surface)), rotate_(rotate) {}

MediaCodecVideoDecoder::~MediaCodecVideoDecoder() {
  {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    if (codec_->codec) {
      DeleteCodecLocked();
    }
  }
  // After the codec: it may render into the placeholder until deleted.
  if (placeholder_) {
    for (AImage* image : held_images_) {
      AImage_delete(image);
    }
    AImageReader_delete(placeholder_);
  }
}

void MediaCodecVideoDecoder::DeleteCodecLocked() {
  AMediaCodec_stop(codec_->codec);
  AMediaCodec_delete(codec_->codec);
  codec_->codec = nullptr;
  if (hardware_) {
    hardware_codecs--;
  }
}

ANativeWindow* MediaCodecVideoDecoder::TargetWindowLocked() {
  if (surface_) {
    return static_cast<ANativeWindow*>(surface_.get());
  }
  if (!placeholder_) {
    AImageReader* reader = nullptr;
    if (AImageReader_newWithUsage(
            std::max(coded_width_, 1), std::max(coded_height_, 1),
            AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
            4 + HeldSurfaceImages(), &reader) != AMEDIA_OK) {
      LOGE("cannot create a placeholder ImageReader");
      return nullptr;
    }
    AImageReader_ImageListener listener = {&held_images_, &DiscardImages};
    AImageReader_setImageListener(reader, &listener);
    placeholder_ = reader;
  }
  ANativeWindow* window = nullptr;
  AImageReader_getWindow(placeholder_, &window);
  return window;
}

bool MediaCodecVideoDecoder::Initialize(const VideoConfig& config,
                                        std::string* error) {
  codec_type_ = config.codec;
  switch (config.codec) {
    case VideoCodec::kH264:
    case VideoCodec::kHEVC:
      if (!converter_.Initialize(config)) {
        *error = "malformed " + config.codec_name + " extradata";
        return false;
      }
      break;
    case VideoCodec::kVP8:
    case VideoCodec::kVP9:
      break;
    case VideoCodec::kMPEG2:
    case VideoCodec::kMPEG4:
      // Elementary sequence/VOL configuration goes to csd-0 unchanged.
      av1c_ = config.extradata;
      break;
    case VideoCodec::kAV1:
      // av1C, which MediaCodec takes as csd-0 (as MediaExtractor gives it),
      // if the container has one; the sequence header comes in band too.
      if (config.extradata.size() >= 4 && config.extradata[0] == 0x81) {
        av1c_ = config.extradata;
      }
      break;
    default:
      *error = "MediaCodec: unsupported video codec";
      return false;
  }
  rotation_ = rotate_ ? config.rotation : 0;
  low_delay_ = config.low_delay;
  // A live input may not know the size; the stream's SPS decides it then.
  const int width = config.width > 0 ? config.width : 1920;
  const int height = config.height > 0 ? config.height : 1080;
  return CreateCodec(width, height, converter_.parameter_sets(), error);
}

bool MediaCodecVideoDecoder::CreateCodec(
    int width,
    int height,
    const std::vector<std::vector<uint8_t>>& parameter_sets,
    std::string* error) {
  // Codec2's software decoders from Android 10, OMX's before (none for
  // AV1).
  const char* mime = nullptr;
  std::vector<const char*> names;
  switch (codec_type_) {
    case VideoCodec::kMPEG2:
      mime = "video/mpeg2";
      names = {"c2.android.mpeg2.decoder", "OMX.google.mpeg2.decoder"};
      break;
    case VideoCodec::kMPEG4:
      mime = "video/mp4v-es";
      names = {"c2.android.mpeg4.decoder", "OMX.google.mpeg4.decoder"};
      break;
    case VideoCodec::kHEVC:
      mime = "video/hevc";
      names = {"c2.android.hevc.decoder", "OMX.google.hevc.decoder"};
      break;
    case VideoCodec::kVP8:
      mime = "video/x-vnd.on2.vp8";
      names = {"c2.android.vp8.decoder", "OMX.google.vp8.decoder"};
      break;
    case VideoCodec::kVP9:
      mime = "video/x-vnd.on2.vp9";
      names = {"c2.android.vp9.decoder", "OMX.google.vp9.decoder"};
      break;
    case VideoCodec::kAV1:
      mime = "video/av01";
      names = {"c2.android.av1.decoder", "c2.android.av1-dav1d.decoder"};
      break;
    default:
      mime = "video/avc";
      names = {"c2.android.avc.decoder", "OMX.google.h264.decoder"};
      break;
  }
  AMediaCodec* codec = nullptr;
  std::string selected_name;
  if (codecs_ == Codecs::kSoftwareOnly) {
    for (const char* name : names) {
      if ((codec = AMediaCodec_createCodecByName(name))) {
        selected_name = name;
        break;
      }
    }
  } else {
    codec = AMediaCodec_createDecoderByType(mime);
  }
  if (!codec) {
    *error = std::string("no MediaCodec decoder for ") + mime;
    return false;
  }
  std::string codec_name = MediaCodecName(codec);
  if (codec_name.empty()) {
    codec_name = selected_name;
  }
  hardware_ = codecs_ != Codecs::kSoftwareOnly && !IsSoftwareCodec(codec_name);
  if (!hardware_ && codecs_ == Codecs::kHardwareOnly) {
    AMediaCodec_delete(codec);
    *error =
        "only a software MediaCodec decoder (" + codec_name + ") for " + mime;
    return false;
  }

  AMediaFormat* format = AMediaFormat_new();
  AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, width);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, height);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,
                        std::max(width * height, 2 << 20));
  if (rotation_ != 0) {
    // MediaCodec applies it as the buffers' transform when rendering into
    // the window. Clockwise, like VideoConfig::rotation. The key's constant,
    // AMEDIAFORMAT_KEY_ROTATION, is API 28; the key itself works from 23.
    AMediaFormat_setInt32(format, "rotation-degrees", rotation_);
  }
  // Parameter sets also go in band before every keyframe; codec specific
  // data covers decoders that want them at configure time.
  std::vector<uint8_t> csd[2];
  if (!av1c_.empty()) {
    csd[0] = av1c_;
  }
  for (const auto& nal : parameter_sets) {
    const int type = converter_.NalType(nal);
    // H.264: SPS in csd-0, PPS in csd-1. HEVC: all in csd-0.
    const int slot = !converter_.hevc() && type == 8 ? 1 : 0;
    AnnexBConverter::AppendNal(nal.data(), nal.size(), &csd[slot]);
  }
  for (int slot = 0; slot < 2; ++slot) {
    if (!csd[slot].empty()) {
      AMediaFormat_setBuffer(format, slot ? "csd-1" : "csd-0", csd[slot].data(),
                             csd[slot].size());
    }
  }

  coded_width_ = width;
  coded_height_ = height;
  width_ = width;
  height_ = height;
  // Live input wants each frame out as soon as it is decoded: low latency
  // mode (KEY_LOW_LATENCY, API 30; ignored before), and on Qualcomm's H.264
  // decoders output in decode order, which otherwise hold back streams with
  // POC type 0 and no VUI reorder limit even in low latency mode (ported
  // from flutter-airplay's android_video.cpp). Live input has no B-frames,
  // as VTVideoDecoder's low_delay also assumes. A codec that rejects them
  // gets a fresh instance configured without them (0, their default).
  const bool qualcomm = codec_type_ == VideoCodec::kH264 &&
                        (codec_name.rfind("c2.qti.", 0) == 0 ||
                         codec_name.rfind("OMX.qcom.", 0) == 0);
  const char* kDecodeOrder = "vendor.qti-ext-dec-picture-order.enable";
  int attempt = low_delay_ ? (qualcomm ? 0 : 1) : 2;
  std::lock_guard<std::mutex> lock(codec_->mutex);
  window_ = TargetWindowLocked();
  codec_->output_failed = false;
  media_status_t status = AMEDIA_ERROR_UNKNOWN;
  for (; window_ && attempt <= 2; ++attempt) {
    if (low_delay_) {
      AMediaFormat_setInt32(format, kDecodeOrder, attempt == 0);
      AMediaFormat_setInt32(format, "low-latency", attempt <= 1);
    }
    status = AMediaCodec_configure(codec, format, window_, nullptr, 0);
    if (status == AMEDIA_OK || attempt == 2) {
      break;
    }
    LOGW("%s rejected low latency setup %d: %d", codec_name.c_str(), attempt,
         status);
    AMediaCodec_delete(codec);
    codec = codec_name.empty()
                ? AMediaCodec_createDecoderByType(mime)
                : AMediaCodec_createCodecByName(codec_name.c_str());
    if (!codec) {
      AMediaFormat_delete(format);
      *error = "cannot create " +
               (codec_name.empty() ? std::string(mime) : codec_name) + " again";
      return false;
    }
  }
  AMediaFormat_delete(format);
  if (status == AMEDIA_OK) {
    const int limit = hardware_ ? MaxHardwareCodecs() : 0;
    if (limit > 0 && hardware_codecs >= limit) {
      LOGW("debug.lychee.max_hw_video_codecs: %d open", limit);
      status = AMEDIA_ERROR_UNKNOWN;
    } else {
      status = AMediaCodec_start(codec);
    }
  }
  if (status != AMEDIA_OK) {
    AMediaCodec_delete(codec);
    *error = codec_name + " failed to start: " + std::to_string(status);
    return false;
  }
  codec_->codec = codec;
  if (hardware_) {
    hardware_codecs++;
  }
  LOGI("%s opened for %s %dx%d%s", codec_name.c_str(), mime, width, height,
       attempt == 0   ? ", low latency, decode order"
       : attempt == 1 ? ", low latency"
                      : "");
  return true;
}

bool MediaCodecVideoDecoder::Restart(int width,
                                     int height,
                                     const OutputCallback& output) {
  // Codecs should take a new size in band and report it as a new output
  // format, but some draw the new size into the old buffers (the
  // emulator's c2.goldfish.h264.decoder: a 640x360 picture in the corner of
  // a 1280x720 one). A new codec decodes any size; this is what ExoPlayer
  // does for codecs without adaptive playback, and VideoToolbox's path for
  // a new resolution (vt_video_decoder.cc).
  LOGI("coded size %dx%d -> %dx%d: restarting the codec", coded_width_,
       coded_height_, width, height);
  if (queued_) {
    // Frames decoded so far go out. The window takes one producer at a time,
    // so the new codec starts once they have been shown (or dropped).
    if (!DrainToEnd(output)) {
      return false;
    }
    const int64_t deadline = MonotonicMicros() + kRestartTimeoutUs;
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(codec_->mutex);
        if (codec_->outstanding == 0) {
          break;
        }
      }
      if (MonotonicMicros() >= deadline) {
        LOGW("frames of the old codec not shown in time; dropping them");
        break;
      }
      usleep(5000);
    }
  }
  {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    DeleteCodecLocked();
    codec_->epoch++;
    codec_->outstanding = 0;
  }
  durations_.clear();
  end_of_stream_ = false;
  inputs_without_output_ = 0;
  queued_ = false;
  std::string error;
  if (!CreateCodec(width, height, InBandParameterSets(annexb_, converter_),
                   &error)) {
    LOGE("%s", error.c_str());
    return false;
  }
  return true;
}

void MediaCodecVideoDecoder::SetVideoSurface(std::shared_ptr<void> surface) {
  std::lock_guard<std::mutex> lock(codec_->mutex);
  surface_ = std::move(surface);
  if (!codec_->codec) {
    return;
  }
  ANativeWindow* window = TargetWindowLocked();
  if (!window || window == window_) {
    return;
  }
  media_status_t status = AMediaCodec_setOutputSurface(codec_->codec, window);
  if (status != AMEDIA_OK) {
    LOGW("setOutputSurface failed: %d", status);
    codec_->output_failed = true;
    return;
  }
  window_ = window;
}

bool MediaCodecVideoDecoder::Decode(const EncodedPacket& packet,
                                    const OutputCallback& output) {
  if (packet.end_of_stream) {
    return DrainToEnd(output);
  }

  // VP8, VP9 and AV1 go in as they are; a new size in band comes out as
  // a new output format.
  const bool annexb =
      codec_type_ == VideoCodec::kH264 || codec_type_ == VideoCodec::kHEVC;
  annexb_.clear();
  // Both start-code widths are valid Annex B. Goldfish's H.264 decoder
  // nevertheless stops returning frames for SPS/PPS followed by a
  // three-byte IDR code at a seek. Match the four-byte codes produced
  // for length-prefixed input; the NAL payloads stay untouched.
  if (annexb && !converter_.Convert(packet.buffer->data(), packet.size(),
                                    packet.keyframe, &annexb_, true)) {
    LOGW("skipping a malformed packet at %lld",
         static_cast<long long>(packet.pts));
    return true;
  }
  AccessUnitInfo access_unit;
  if (annexb &&
      ParseAccessUnit(annexb_.data(), annexb_.size(), converter_.hevc(),
                      &access_unit) &&
      access_unit.has_sps &&
      (access_unit.width != coded_width_ ||
       access_unit.height != coded_height_) &&
      !Restart(access_unit.width, access_unit.height, output)) {
    return false;
  }
  int64_t pts = packet.pts != kNoTimestamp ? packet.pts : packet.dts;
  if (pts == kNoTimestamp) {
    pts = last_pts_ + 1;
  }
  last_pts_ = pts;
  // Bounded in case a codec never returns some frames.
  if (durations_.size() >= 64) {
    durations_.pop_front();
  }
  durations_.emplace_back(pts, packet.duration);
  if (++inputs_without_output_ > kMaxInputsWithoutOutput) {
    LOGE("no frame from %d packets: the codec cannot decode this stream",
         kMaxInputsWithoutOutput);
    return false;
  }
  const uint8_t* data = annexb ? annexb_.data() : packet.buffer->data();
  const size_t size = annexb ? annexb_.size() : packet.size();
  return QueueInput(data, size, pts, 0, output) && DrainOutput(output);
}

bool MediaCodecVideoDecoder::DrainToEnd(const OutputCallback& output) {
  if (!QueueInput(nullptr, 0, last_pts_, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM,
                  output)) {
    return false;
  }
  const int64_t deadline = MonotonicMicros() + kEndOfStreamTimeoutUs;
  while (!end_of_stream_ && MonotonicMicros() < deadline) {
    if (aborted_ || !DrainOutput(output)) {
      return false;
    }
    if (!end_of_stream_) {
      usleep(kDequeueTimeoutUs);
    }
  }
  return true;
}

bool MediaCodecVideoDecoder::QueueInput(const uint8_t* data,
                                        size_t size,
                                        int64_t pts,
                                        uint32_t flags,
                                        const OutputCallback& output) {
  AMediaCodec* codec = codec_->codec;
  for (;;) {
    // A codec whose hardware stopped answering (MediaTek's VCP after an IPI
    // failure) never gives an input buffer back: the renderer counts that
    // as a hang and aborts, and the codec is then deleted, which frees the
    // hardware instance for the next one.
    if (aborted_) {
      return false;
    }
    // Input buffers come back only as frames are decoded, which needs free
    // output buffers: hand those out while waiting.
    if (!DrainOutput(output)) {
      return false;
    }
    ssize_t index = AMediaCodec_dequeueInputBuffer(codec, kDequeueTimeoutUs);
    if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
      continue;
    }
    if (index < 0) {
      LOGE("dequeueInputBuffer failed: %zd", index);
      return false;
    }
    size_t capacity = 0;
    uint8_t* buffer = AMediaCodec_getInputBuffer(codec, index, &capacity);
    if (!buffer || capacity < size) {
      LOGE("input buffer of %zu bytes for a %zu-byte packet", capacity, size);
      return false;
    }
    if (size) {
      memcpy(buffer, data, size);
    }
    media_status_t status =
        AMediaCodec_queueInputBuffer(codec, index, 0, size, pts, flags);
    if (status != AMEDIA_OK) {
      LOGE("queueInputBuffer failed: %d", status);
      return false;
    }
    queued_ = true;
    return true;
  }
}

bool MediaCodecVideoDecoder::DrainOutput(const OutputCallback& output) {
  if (codec_->output_failed) return false;
  AMediaCodec* codec = codec_->codec;
  for (;;) {
    AMediaCodecBufferInfo info = {};
    ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, 0);
    if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
      return true;
    }
    if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      AMediaFormat* format = AMediaCodec_getOutputFormat(codec);
      VisibleSize(format, &width_, &height_);
      // MediaFormat.COLOR_TRANSFER_*: what the decoder read from the VUI.
      int32_t transfer = 0;
      if (AMediaFormat_getInt32(format, "color-transfer", &transfer)) {
        switch (transfer) {
          case 1:  // LINEAR
            color_transfer_ = 8;
            break;
          case 3:  // SDR_VIDEO (BT.709 / BT.601)
            color_transfer_ = 1;
            break;
          case 6:  // ST2084 (PQ)
            color_transfer_ = 16;
            break;
          case 7:  // HLG
            color_transfer_ = 18;
            break;
          default:
            break;
        }
      }
      LOGI("output format: %s", AMediaFormat_toString(format));
      AMediaFormat_delete(format);
      continue;
    }
    if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
      continue;
    }
    if (index < 0) {
      LOGE("dequeueOutputBuffer failed: %zd", index);
      return false;
    }
    auto buffer = std::make_shared<OutputBuffer>(codec_, index);
    if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
      end_of_stream_ = true;
      if (info.size == 0) {
        continue;
      }
    }
    auto frame = std::make_shared<VideoFrame>();
    frame->storage = VideoFrameStorage::kAndroidSurface;
    frame->width = width_;
    frame->height = height_;
    frame->pts = info.presentationTimeUs;
    auto duration = std::find_if(
        durations_.begin(), durations_.end(),
        [&](const auto& d) { return d.first == info.presentationTimeUs; });
    if (duration != durations_.end()) {
      frame->duration = duration->second;
      durations_.erase(duration);
    }
    frame->present = [buffer](int64_t display_time) {
      buffer->Release(true, display_time * 1000);
    };
    frame->owner = std::move(buffer);
    inputs_without_output_ = 0;
    output(std::move(frame));
  }
}

void MediaCodecVideoDecoder::Flush() {
  {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    media_status_t status =
        codec_->codec ? AMediaCodec_flush(codec_->codec) : AMEDIA_OK;
    if (status != AMEDIA_OK) {
      LOGW("flush failed: %d", status);
    }
    codec_->epoch++;
    codec_->outstanding = 0;
  }
  durations_.clear();
  end_of_stream_ = false;
  inputs_without_output_ = 0;
  queued_ = false;
}

}  // namespace lychee
