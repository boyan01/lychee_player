#define LOG_TAG "matroska"

#include "backends/demuxers/matroska/ebml.h"

#include <algorithm>
#include <cstring>

#include "base/log.h"

namespace lychee {

namespace ebml {

bool ReadVint(const uint8_t* data,
              size_t size,
              size_t* pos,
              bool id,
              uint64_t* value,
              bool* unknown,
              int* length) {
  if (*pos >= size || data[*pos] == 0) {
    return false;
  }
  const uint8_t first = data[*pos];
  int bytes = 1;
  while (!(first & (0x80 >> (bytes - 1)))) {
    ++bytes;
  }
  if ((id && bytes > 4) || size - *pos < static_cast<size_t>(bytes)) {
    return false;
  }
  uint64_t v = id ? first : first & (0xff >> bytes);
  bool all_ones = v == (0xffu >> bytes);
  for (int i = 1; i < bytes; ++i) {
    const uint8_t byte = data[*pos + i];
    v = (v << 8) | byte;
    all_ones = all_ones && byte == 0xff;
  }
  *pos += bytes;
  *value = v;
  if (unknown) {
    *unknown = !id && all_ones;
  }
  if (length) {
    *length = bytes;
  }
  return true;
}

std::vector<Child> Children(const uint8_t* data, size_t size) {
  std::vector<Child> children;
  size_t pos = 0;
  while (pos < size) {
    uint64_t id = 0;
    uint64_t length = 0;
    bool unknown = false;
    if (!ReadVint(data, size, &pos, true, &id) ||
        !ReadVint(data, size, &pos, false, &length, &unknown)) {
      break;
    }
    if (unknown) {
      length = size - pos;
    }
    if (length > size - pos) {
      break;
    }
    children.push_back(
        {static_cast<uint32_t>(id), data + pos, static_cast<size_t>(length)});
    pos += static_cast<size_t>(length);
  }
  return children;
}

uint64_t UInt(const Child& child) {
  uint64_t value = 0;
  for (size_t i = 0; i < child.size && i < 8; ++i) {
    value = (value << 8) | child.data[i];
  }
  return value;
}

int64_t SignedInt(const Child& child) {
  if (child.size == 0 || child.size > 8) {
    return 0;
  }
  uint64_t value = UInt(child);
  const unsigned bits = static_cast<unsigned>(child.size) * 8;
  if (bits < 64 && (value >> (bits - 1)) & 1) {
    value |= ~uint64_t{0} << bits;
  }
  return static_cast<int64_t>(value);
}

double Float(const Child& child) {
  if (child.size == 4) {
    uint32_t bits = static_cast<uint32_t>(UInt(child));
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
  }
  if (child.size == 8) {
    uint64_t bits = UInt(child);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
  }
  return 0;
}

std::string String(const Child& child) {
  const auto* text = reinterpret_cast<const char*>(child.data);
  return std::string(text, strnlen(text, child.size));
}

std::vector<uint8_t> Binary(const Child& child) {
  return std::vector<uint8_t>(child.data, child.data + child.size);
}

bool IsTopLevel(uint32_t id) {
  switch (id) {
    case kCluster:
    case kCues:
    case kTags:
    case kAttachments:
    case kChapters:
    case kSeekHead:
    case kInfo:
    case kTracks:
    case kSegment:
    case kEbml:
      return true;
    default:
      return false;
  }
}

std::vector<uint8_t> AacConfig(const std::string& codec_id,
                               int sample_rate,
                               int channels) {
  int object_type = 2;
  if (codec_id.find("/MAIN") != std::string::npos) {
    object_type = 1;
  } else if (codec_id.find("/SSR") != std::string::npos) {
    object_type = 3;
  } else if (codec_id.find("/LTP") != std::string::npos) {
    object_type = 4;
  }
  static const int kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                               22050, 16000, 12000, 11025, 8000,  7350};
  int index = 4;
  for (int i = 0; i < 13; ++i) {
    if (kRates[i] == sample_rate) {
      index = i;
    }
  }
  const int config =
      (object_type << 11) | (index << 7) | ((channels & 0xf) << 3);
  return {static_cast<uint8_t>(config >> 8), static_cast<uint8_t>(config)};
}

void MapVideoCodec(const std::string& id, VideoConfig* config) {
  static const struct {
    const char* id;
    VideoCodec codec;
    const char* name;
  } kCodecs[] = {
      {"V_MPEG4/ISO/AVC", VideoCodec::kH264, "h264"},
      {"V_MPEGH/ISO/HEVC", VideoCodec::kHEVC, "hevc"},
      {"V_VP8", VideoCodec::kVP8, "vp8"},
      {"V_VP9", VideoCodec::kVP9, "vp9"},
      {"V_AV1", VideoCodec::kAV1, "av1"},
      {"V_MPEG2", VideoCodec::kMPEG2, "mpeg2video"},
      {"V_MPEG4/ISO/ASP", VideoCodec::kMPEG4, "mpeg4"},
      {"V_MPEG4/ISO/SP", VideoCodec::kMPEG4, "mpeg4"},
      {"V_MPEG4/ISO/AP", VideoCodec::kMPEG4, "mpeg4"},
  };
  for (const auto& codec : kCodecs) {
    if (id == codec.id) {
      config->codec = codec.codec;
      config->codec_name = codec.name;
      return;
    }
  }
  config->codec = VideoCodec::kOther;
  config->codec_name = id;
}

void MapAudioCodec(const std::string& id, AudioConfig* config) {
  static const struct {
    const char* id;
    AudioCodec codec;
    const char* name;
  } kCodecs[] = {
      {"A_OPUS", AudioCodec::kOpus, "opus"},
      {"A_FLAC", AudioCodec::kFLAC, "flac"},
      {"A_MPEG/L3", AudioCodec::kMP3, "mp3"},
      {"A_VORBIS", AudioCodec::kVorbis, "vorbis"},
      {"A_AC3", AudioCodec::kAC3, "ac3"},
      {"A_EAC3", AudioCodec::kEAC3, "eac3"},
      {"A_ALAC", AudioCodec::kALAC, "alac"},
      {"A_PCM/INT/LIT", AudioCodec::kPCM, "pcm"},
  };
  if (id.rfind("A_AAC", 0) == 0) {
    config->codec = AudioCodec::kAAC;
    config->codec_name = "aac";
    return;
  }
  for (const auto& codec : kCodecs) {
    if (id == codec.id) {
      config->codec = codec.codec;
      config->codec_name = codec.name;
      return;
    }
  }
  config->codec = AudioCodec::kOther;
  config->codec_name = id;
}

void MapSubtitleCodec(const std::string& id, SubtitleConfig* config) {
  static const struct {
    const char* id;
    const char* name;
    bool text;
  } kCodecs[] = {
      {"S_TEXT/UTF8", "subrip", true},
      {"S_TEXT/ASCII", "subrip", true},
      {"S_TEXT/ASS", "ass", true},
      {"S_TEXT/SSA", "ass", true},
      {"S_ASS", "ass", true},
      {"S_SSA", "ass", true},
      {"S_TEXT/WEBVTT", "webvtt", true},
      {"D_WEBVTT/SUBTITLES", "webvtt", true},
      {"D_WEBVTT/CAPTIONS", "webvtt", true},
      {"S_HDMV/PGS", "hdmv_pgs_subtitle", false},
      {"S_DVBSUB", "dvb_subtitle", false},
      {"S_VOBSUB", "dvd_subtitle", false},
  };
  for (const auto& codec : kCodecs) {
    if (id == codec.id) {
      config->codec_name = codec.name;
      config->text = codec.text;
      return;
    }
  }
  config->codec_name = id;
}

bool ParseBlockLacing(const uint8_t* data,
                      size_t size,
                      size_t* pos,
                      int lacing,
                      uint64_t track_number,
                      std::vector<size_t>* sizes) {
  sizes->clear();
  if (lacing == 0) {
    sizes->push_back(size - *pos);
    return true;
  }
  if (*pos >= size) {
    LOGW("malformed lacing skipped");
    return false;
  }
  const size_t count = data[(*pos)++] + 1u;
  size_t total = 0;
  auto add = [&](uint64_t frame) {
    if (frame > size - *pos || total > size - *pos - frame) {
      return false;
    }
    sizes->push_back(static_cast<size_t>(frame));
    total += static_cast<size_t>(frame);
    return true;
  };
  bool ok = true;
  if (lacing == 1) {
    for (size_t i = 0; i + 1 < count && ok; ++i) {
      uint64_t frame = 0;
      uint8_t byte;
      do {
        ok = *pos < size;
        byte = ok ? data[(*pos)++] : 0;
        frame += byte;
      } while (ok && byte == 255);
      ok = ok && add(frame);
    }
  } else if (lacing == 3 && count > 1) {
    uint64_t first = 0;
    ok = ReadVint(data, size, pos, false, &first) && add(first);
    auto frame = static_cast<int64_t>(std::min<uint64_t>(first, size));
    for (size_t i = 1; i + 1 < count && ok; ++i) {
      uint64_t raw = 0;
      int length = 0;
      ok = ReadVint(data, size, pos, false, &raw, nullptr, &length);
      if (!ok) {
        break;
      }
      frame +=
          static_cast<int64_t>(raw) - ((int64_t{1} << (7 * length - 1)) - 1);
      ok = frame >= 0 && add(static_cast<uint64_t>(frame));
    }
  }
  if (ok && lacing == 2) {
    ok = (size - *pos) % count == 0;
    sizes->assign(count, (size - *pos) / count);
  } else if (ok) {
    ok = total <= size - *pos;
    if (ok) {
      sizes->push_back(size - *pos - total);
    }
  }
  if (!ok || sizes->size() != count) {
    LOGW("track %llu: malformed lacing; block skipped",
         static_cast<unsigned long long>(track_number));
    return false;
  }
  return true;
}

}  // namespace ebml

}  // namespace lychee
