#include "backends/platform/ffmpeg/ffmpeg_common.h"

#include <cerrno>
#include <cstring>

#include "media/error.h"

extern "C" {
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

namespace lychee {

FFmpegCodecParams::FFmpegCodecParams(const AVCodecParameters* source)
    : parameters(avcodec_parameters_alloc()) {
  avcodec_parameters_copy(parameters, source);
}

FFmpegCodecParams::~FFmpegCodecParams() {
  avcodec_parameters_free(&parameters);
}

bool FFmpegCodecParams::Matches(const CodecPrivate& other) const {
  const auto* next = dynamic_cast<const FFmpegCodecParams*>(&other);
  if (!next || !parameters || !next->parameters) {
    return false;
  }
  const auto& a = *parameters;
  const auto& b = *next->parameters;
  // Extradata, dimensions, sample rate and channel count are also in
  // the portable config. Side data may carry more decoder setup.
  if (a.codec_id != b.codec_id || a.codec_type != b.codec_type ||
      a.codec_tag != b.codec_tag || a.format != b.format ||
      a.profile != b.profile || a.level != b.level ||
      a.bits_per_coded_sample != b.bits_per_coded_sample ||
      a.bits_per_raw_sample != b.bits_per_raw_sample ||
      a.nb_coded_side_data != b.nb_coded_side_data) {
    return false;
  }
  for (int i = 0; i < a.nb_coded_side_data; ++i) {
    const auto& left = a.coded_side_data[i];
    const auto& right = b.coded_side_data[i];
    if (left.type != right.type || left.size != right.size ||
        (left.size && memcmp(left.data, right.data, left.size) != 0)) {
      return false;
    }
  }
  if (a.codec_type == AVMEDIA_TYPE_AUDIO) {
    // These decoders derive their coding mode from the declared bitrate.
    // For ordinary VBR tracks it is only an average over this file.
    const bool uses_bitrate =
        a.codec_id == AV_CODEC_ID_WMAV1 || a.codec_id == AV_CODEC_ID_WMAV2 ||
        a.codec_id == AV_CODEC_ID_SIPR || a.codec_id == AV_CODEC_ID_ILBC ||
        a.codec_id == AV_CODEC_ID_TWINVQ || a.codec_id == AV_CODEC_ID_METASOUND;
    return av_channel_layout_compare(&a.ch_layout, &b.ch_layout) == 0 &&
           a.block_align == b.block_align && a.frame_size == b.frame_size &&
           a.initial_padding == b.initial_padding &&
           a.trailing_padding == b.trailing_padding &&
           a.seek_preroll == b.seek_preroll &&
           (!uses_bitrate || a.bit_rate == b.bit_rate);
  }
  const auto same_ratio = [](AVRational left, AVRational right) {
    return (left.num == right.num && left.den == right.den) ||
           av_cmp_q(left, right) == 0;
  };
  return a.codec_type == AVMEDIA_TYPE_VIDEO && a.field_order == b.field_order &&
         a.video_delay == b.video_delay && a.color_range == b.color_range &&
         a.color_space == b.color_space &&
         a.color_primaries == b.color_primaries && a.color_trc == b.color_trc &&
         a.chroma_location == b.chroma_location &&
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(62, 15, 100)
         a.alpha_mode == b.alpha_mode &&
#endif
         same_ratio(a.sample_aspect_ratio, b.sample_aspect_ratio) &&
         same_ratio(a.framerate, b.framerate);
}

std::string AVErrorString(int error) {
  char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(error, buffer, sizeof(buffer));
  return buffer;
}

std::string AVErrorTag(int error, bool network) {
  switch (error) {
    case AVERROR_HTTP_BAD_REQUEST:
      return ErrorTag(ErrorKind::kHttp, 400);
    case AVERROR_HTTP_UNAUTHORIZED:
      return ErrorTag(ErrorKind::kHttp, 401);
    case AVERROR_HTTP_FORBIDDEN:
      return ErrorTag(ErrorKind::kHttp, 403);
    case AVERROR_HTTP_NOT_FOUND:
      return ErrorTag(ErrorKind::kHttp, 404);
#if defined(AVERROR_HTTP_TOO_MANY_REQUESTS)
    case AVERROR_HTTP_TOO_MANY_REQUESTS:
      return ErrorTag(ErrorKind::kHttp, 429);
#endif
    // FFmpeg's http keeps the exact status to itself.
    case AVERROR_HTTP_OTHER_4XX:
    case AVERROR_HTTP_SERVER_ERROR:
      return ErrorTag(ErrorKind::kHttp, 0);
    case AVERROR_INVALIDDATA:
    case AVERROR_DEMUXER_NOT_FOUND:
    case AVERROR_STREAM_NOT_FOUND:
      return ErrorTag(ErrorKind::kFormat);
    case AVERROR(ECONNREFUSED):
    case AVERROR(ECONNRESET):
    case AVERROR(ECONNABORTED):
    case AVERROR(ETIMEDOUT):
    case AVERROR(EHOSTUNREACH):
    case AVERROR(ENETUNREACH):
    case AVERROR(ENETDOWN):
    case AVERROR(EPIPE):
      return ErrorTag(ErrorKind::kNetwork);
    case AVERROR(EIO):
      return network ? ErrorTag(ErrorKind::kNetwork) : "";
    case AVERROR(ENOENT):
    case AVERROR(EACCES):
    case AVERROR(EPERM):
      return network ? "" : ErrorTag(ErrorKind::kFile);
    default:
      return "";
  }
}

VideoCodec VideoCodecFromAVCodecID(AVCodecID id) {
  switch (id) {
    case AV_CODEC_ID_H264:
      return VideoCodec::kH264;
    case AV_CODEC_ID_HEVC:
      return VideoCodec::kHEVC;
    case AV_CODEC_ID_VP8:
      return VideoCodec::kVP8;
    case AV_CODEC_ID_VP9:
      return VideoCodec::kVP9;
    case AV_CODEC_ID_AV1:
      return VideoCodec::kAV1;
    case AV_CODEC_ID_MPEG2VIDEO:
      return VideoCodec::kMPEG2;
    case AV_CODEC_ID_MPEG4:
      return VideoCodec::kMPEG4;
    case AV_CODEC_ID_WMV1:
      return VideoCodec::kWMV1;
    case AV_CODEC_ID_WMV2:
      return VideoCodec::kWMV2;
    case AV_CODEC_ID_WMV3:
      return VideoCodec::kWMV3;
    case AV_CODEC_ID_VC1:
      return VideoCodec::kVC1;
    case AV_CODEC_ID_NONE:
      return VideoCodec::kUnknown;
    default:
      return VideoCodec::kOther;
  }
}

AudioCodec AudioCodecFromAVCodecID(AVCodecID id) {
  switch (id) {
    case AV_CODEC_ID_AAC:
      return AudioCodec::kAAC;
    case AV_CODEC_ID_MP3:
      return AudioCodec::kMP3;
    case AV_CODEC_ID_MP2:
      return AudioCodec::kMP2;
    case AV_CODEC_ID_OPUS:
      return AudioCodec::kOpus;
    case AV_CODEC_ID_VORBIS:
      return AudioCodec::kVorbis;
    case AV_CODEC_ID_FLAC:
      return AudioCodec::kFLAC;
    case AV_CODEC_ID_ALAC:
      return AudioCodec::kALAC;
    case AV_CODEC_ID_AC3:
      return AudioCodec::kAC3;
    case AV_CODEC_ID_EAC3:
      return AudioCodec::kEAC3;
    case AV_CODEC_ID_PCM_S16LE:
    case AV_CODEC_ID_PCM_S16BE:
    case AV_CODEC_ID_PCM_S24LE:
    case AV_CODEC_ID_PCM_S32LE:
    case AV_CODEC_ID_PCM_F32LE:
      return AudioCodec::kPCM;
    case AV_CODEC_ID_WMAV2:
      return AudioCodec::kWMA2;
    case AV_CODEC_ID_WMAPRO:
      return AudioCodec::kWMAPro;
    case AV_CODEC_ID_WMALOSSLESS:
      return AudioCodec::kWMALossless;
    case AV_CODEC_ID_NONE:
      return AudioCodec::kUnknown;
    default:
      return AudioCodec::kOther;
  }
}

AVCodecID AVCodecIDFromVideoCodec(VideoCodec codec) {
  switch (codec) {
    case VideoCodec::kH264:
      return AV_CODEC_ID_H264;
    case VideoCodec::kHEVC:
      return AV_CODEC_ID_HEVC;
    case VideoCodec::kVP8:
      return AV_CODEC_ID_VP8;
    case VideoCodec::kVP9:
      return AV_CODEC_ID_VP9;
    case VideoCodec::kAV1:
      return AV_CODEC_ID_AV1;
    case VideoCodec::kMPEG2:
      return AV_CODEC_ID_MPEG2VIDEO;
    case VideoCodec::kMPEG4:
      return AV_CODEC_ID_MPEG4;
    case VideoCodec::kWMV1:
      return AV_CODEC_ID_WMV1;
    case VideoCodec::kWMV2:
      return AV_CODEC_ID_WMV2;
    case VideoCodec::kWMV3:
      return AV_CODEC_ID_WMV3;
    case VideoCodec::kVC1:
      return AV_CODEC_ID_VC1;
    case VideoCodec::kOther:
    case VideoCodec::kUnknown:
      break;
  }
  return AV_CODEC_ID_NONE;
}

AVCodecID AVCodecIDFromAudioCodec(AudioCodec codec) {
  switch (codec) {
    case AudioCodec::kAAC:
      return AV_CODEC_ID_AAC;
    case AudioCodec::kMP3:
      return AV_CODEC_ID_MP3;
    case AudioCodec::kMP2:
      return AV_CODEC_ID_MP2;
    case AudioCodec::kOpus:
      return AV_CODEC_ID_OPUS;
    case AudioCodec::kVorbis:
      return AV_CODEC_ID_VORBIS;
    case AudioCodec::kFLAC:
      return AV_CODEC_ID_FLAC;
    case AudioCodec::kALAC:
      return AV_CODEC_ID_ALAC;
    case AudioCodec::kAC3:
      return AV_CODEC_ID_AC3;
    case AudioCodec::kEAC3:
      return AV_CODEC_ID_EAC3;
    case AudioCodec::kPCM:
    case AudioCodec::kWMA2:
      return AV_CODEC_ID_WMAV2;
    case AudioCodec::kWMAPro:
      return AV_CODEC_ID_WMAPRO;
    case AudioCodec::kWMALossless:
      return AV_CODEC_ID_WMALOSSLESS;
    case AudioCodec::kOther:
    case AudioCodec::kUnknown:
      break;
  }
  return AV_CODEC_ID_NONE;
}

bool FFmpegDecodes(VideoCodec codec) {
  const AVCodecID id = AVCodecIDFromVideoCodec(codec);
  return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

bool FFmpegDecodes(AudioCodec codec) {
  const AVCodecID id = AVCodecIDFromAudioCodec(codec);
  return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

namespace {

void CopyExtradata(const std::vector<uint8_t>& extradata,
                   AVCodecParameters* parameters) {
  if (extradata.empty()) {
    return;
  }
  parameters->extradata = static_cast<uint8_t*>(
      av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
  memcpy(parameters->extradata, extradata.data(), extradata.size());
  parameters->extradata_size = static_cast<int>(extradata.size());
}

const AVCodecParameters* AttachedParameters(
    const std::shared_ptr<const CodecPrivate>& codec_private) {
  auto* params = dynamic_cast<const FFmpegCodecParams*>(codec_private.get());
  return params ? params->parameters : nullptr;
}

}  // namespace

AVCodecParameters* CreateCodecParameters(const VideoConfig& config) {
  AVCodecParameters* parameters = avcodec_parameters_alloc();
  if (const AVCodecParameters* attached =
          AttachedParameters(config.codec_private)) {
    avcodec_parameters_copy(parameters, attached);
    return parameters;
  }
  parameters->codec_type = AVMEDIA_TYPE_VIDEO;
  parameters->codec_id = AVCodecIDFromVideoCodec(config.codec);
  parameters->width = config.width;
  parameters->height = config.height;
  CopyExtradata(config.extradata, parameters);
  return parameters;
}

AVCodecParameters* CreateCodecParameters(const AudioConfig& config) {
  AVCodecParameters* parameters = avcodec_parameters_alloc();
  if (const AVCodecParameters* attached =
          AttachedParameters(config.codec_private)) {
    avcodec_parameters_copy(parameters, attached);
    return parameters;
  }
  parameters->codec_type = AVMEDIA_TYPE_AUDIO;
  parameters->codec_id = AVCodecIDFromAudioCodec(config.codec);
  parameters->sample_rate = config.sample_rate;
  av_channel_layout_default(&parameters->ch_layout, config.channels);
  CopyExtradata(config.extradata, parameters);
  return parameters;
}

AVCodecParameters* CreateCodecParameters(const SubtitleConfig& config) {
  AVCodecParameters* parameters = avcodec_parameters_alloc();
  if (const AVCodecParameters* attached =
          AttachedParameters(config.codec_private)) {
    avcodec_parameters_copy(parameters, attached);
    return parameters;
  }
  parameters->codec_type = AVMEDIA_TYPE_SUBTITLE;
  if (const AVCodecDescriptor* descriptor =
          avcodec_descriptor_get_by_name(config.codec_name.c_str())) {
    parameters->codec_id = descriptor->id;
  }
  CopyExtradata(config.extradata, parameters);
  return parameters;
}

static_assert(kPacketPadding >= AV_INPUT_BUFFER_PADDING_SIZE,
              "decoders need FFmpeg's padding after packet data");

std::shared_ptr<PacketBuffer> TakePacketBuffer(AVPacket* av_packet) {
  class AVPacketBuffer : public PacketBuffer {
   public:
    explicit AVPacketBuffer(AVPacket* packet) : packet_(packet) {
      data_ = packet->data;
      size_ = static_cast<size_t>(packet->size);
    }
    ~AVPacketBuffer() override { av_packet_free(&packet_); }

   private:
    AVPacket* packet_;
  };
  // Demuxers return reference-counted, padded packets; this only copies if
  // one did not.
  if (av_packet_make_refcounted(av_packet) < 0) {
    av_packet_unref(av_packet);
    return nullptr;
  }
  AVPacket* owned = av_packet_alloc();
  if (!owned) {
    av_packet_unref(av_packet);
    return nullptr;
  }
  av_packet_move_ref(owned, av_packet);
  return std::make_shared<AVPacketBuffer>(owned);
}

int WrapInAVPacket(const EncodedPacket& packet, AVPacket* av_packet) {
  const PacketBuffer& buffer = *packet.buffer;
  auto* reference = new std::shared_ptr<const PacketBuffer>(packet.buffer);
  AVBufferRef* ref = av_buffer_create(
      const_cast<uint8_t*>(buffer.data()), buffer.size() + kPacketPadding,
      [](void* opaque, uint8_t*) {
        delete static_cast<std::shared_ptr<const PacketBuffer>*>(opaque);
      },
      reference, AV_BUFFER_FLAG_READONLY);
  if (!ref) {
    delete reference;
    return AVERROR(ENOMEM);
  }
  av_packet->buf = ref;
  av_packet->data = ref->data;
  av_packet->size = static_cast<int>(buffer.size());
  av_packet->pts = packet.pts == kNoTimestamp ? AV_NOPTS_VALUE : packet.pts;
  av_packet->dts = packet.dts == kNoTimestamp ? AV_NOPTS_VALUE : packet.dts;
  av_packet->duration = packet.duration;
  av_packet->flags = packet.keyframe ? AV_PKT_FLAG_KEY : 0;
  return 0;
}

}  // namespace lychee
