#define LOG_TAG "mp4"

#include "backends/mp4/mp4_moov.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

#include "base/log.h"

namespace lychee {

namespace mp4 {

namespace {

void ParseTrackUserData(const uint8_t* data, size_t size, StreamInfo* info) {
  for (const Box& box : Children(data, size)) {
    if (box.type == FourCC("tagc")) {
      const auto* text = reinterpret_cast<const char*>(box.payload);
      const TrackRole role = TrackRoleFromCharacteristics(
          std::string_view(text, strnlen(text, box.payload_size)));
      if (role != TrackRole::kMain) {
        info->role = role;
      }
      continue;
    }
    if (box.type != FourCC("kind") || box.payload_size < 4) {
      continue;
    }
    const auto* text = reinterpret_cast<const char*>(box.payload + 4);
    const size_t length = box.payload_size - 4;
    const size_t scheme_length = strnlen(text, length);
    if (scheme_length >= length) {
      continue;
    }
    const std::string_view value(
        text + scheme_length + 1,
        strnlen(text + scheme_length + 1, length - scheme_length - 1));
    if (value == "commentary") {
      info->role = TrackRole::kCommentary;
    } else if (value == "description" || value == "descriptions" ||
               value == "main-desc") {
      info->role = TrackRole::kDescription;
    } else if (value == "caption" || value == "captions") {
      info->role = TrackRole::kHearingImpaired;
    } else if (value == "forced-subtitle") {
      info->forced = true;
    }
  }
}

bool ReadDescriptor(Reader* reader, uint8_t* tag, size_t* length) {
  *tag = reader->U8();
  *length = 0;
  for (int i = 0; i < 4; ++i) {
    uint8_t byte = reader->U8();
    *length = (*length << 7) | (byte & 0x7f);
    if (!(byte & 0x80)) {
      break;
    }
  }
  return reader->ok() && *length <= reader->remaining();
}

void ParseEsds(const Box& esds, AudioConfig* config) {
  Reader reader(esds.payload, esds.payload_size);
  reader.Skip(4);
  uint8_t tag;
  size_t length;
  if (!ReadDescriptor(&reader, &tag, &length) || tag != 0x03) {
    return;
  }
  reader.Skip(2);
  uint8_t flags = reader.U8();
  if (flags & 0x80) {
    reader.Skip(2);
  }
  if (flags & 0x40) {
    reader.Skip(reader.U8());
  }
  if (flags & 0x20) {
    reader.Skip(2);
  }
  if (!ReadDescriptor(&reader, &tag, &length) || tag != 0x04) {
    return;
  }
  uint8_t object_type = reader.U8();
  reader.Skip(12);
  switch (object_type) {
    case 0x40:
    case 0x66:
    case 0x67:
    case 0x68:
      config->codec = AudioCodec::kAAC;
      config->codec_name = "aac";
      break;
    case 0x69:
    case 0x6b:
      config->codec = AudioCodec::kMP3;
      config->codec_name = "mp3";
      break;
    default:
      return;
  }
  if (ReadDescriptor(&reader, &tag, &length) && tag == 0x05) {
    config->extradata.assign(reader.current(), reader.current() + length);
  }
}

void ParseVideoEntry(const Box& entry, VideoConfig* config) {
  Reader reader(entry.payload, entry.payload_size);
  reader.Skip(24);
  config->width = reader.U16();
  config->height = reader.U16();
  reader.Skip(50);
  if (!reader.ok()) {
    return;
  }
  switch (entry.type) {
    case FourCC("avc1"):
    case FourCC("avc3"):
      config->codec = VideoCodec::kH264;
      config->codec_name = "h264";
      break;
    case FourCC("hvc1"):
    case FourCC("hev1"):
      config->codec = VideoCodec::kHEVC;
      config->codec_name = "hevc";
      break;
    case FourCC("vp09"):
      config->codec = VideoCodec::kVP9;
      config->codec_name = "vp9";
      break;
    case FourCC("av01"):
      config->codec = VideoCodec::kAV1;
      config->codec_name = "av1";
      break;
    default:
      config->codec = VideoCodec::kOther;
      config->codec_name = FourCCName(entry.type);
      break;
  }
  for (const Box& child : Children(reader.current(), reader.remaining())) {
    if (child.type == FourCC("avcC") || child.type == FourCC("hvcC") ||
        child.type == FourCC("av1C")) {
      config->extradata.assign(child.payload,
                               child.payload + child.payload_size);
    } else if (child.type == FourCC("vpcC")) {
      Reader vpcc(child.payload, child.payload_size);
      if (vpcc.U32() == 0x01000000) {
        vpcc.Skip(2);
        const uint8_t flags = vpcc.U8();
        const uint8_t primaries = vpcc.U8();
        const uint8_t transfer = vpcc.U8();
        const uint8_t matrix = vpcc.U8();
        if (vpcc.ok()) {
          config->color = {primaries, transfer, matrix, (flags & 1) != 0};
        }
      }
    } else if (child.type == FourCC("colr")) {
      Reader colr(child.payload, child.payload_size);
      uint32_t kind = colr.U32();
      if (kind == FourCC("nclx") || kind == FourCC("nclc")) {
        uint16_t primaries = colr.U16();
        uint16_t transfer = colr.U16();
        uint16_t matrix = colr.U16();
        bool full_range = kind == FourCC("nclx") && (colr.U8() & 0x80);
        if (colr.ok()) {
          config->color = {static_cast<uint8_t>(primaries),
                           static_cast<uint8_t>(transfer),
                           static_cast<uint8_t>(matrix), full_range};
        }
      }
    } else if (child.type == FourCC("pasp")) {
      Reader pasp(child.payload, child.payload_size);
      uint32_t h_spacing = pasp.U32();
      uint32_t v_spacing = pasp.U32();
      if (pasp.ok() && h_spacing > 0 && v_spacing > 0) {
        config->sar_num = static_cast<int>(h_spacing);
        config->sar_den = static_cast<int>(v_spacing);
      }
    }
  }
}

void ParseAudioEntry(const Box& entry, AudioConfig* config) {
  Reader reader(entry.payload, entry.payload_size);
  reader.Skip(8);
  uint16_t version = reader.U16();
  reader.Skip(6);
  config->channels = reader.U16();
  reader.Skip(6);
  config->sample_rate = static_cast<int>(reader.U32() >> 16);
  if (version == 1) {
    reader.Skip(16);
  } else if (version == 2) {
    reader.Skip(4);
    uint64_t bits = reader.U64();
    double rate;
    memcpy(&rate, &bits, sizeof(rate));
    config->sample_rate = rate > 0 && rate < 1e7 ? static_cast<int>(rate) : 0;
    config->channels = static_cast<int>(reader.U32());
    reader.Skip(20);
  }
  if (!reader.ok()) {
    return;
  }
  config->codec = AudioCodec::kOther;
  config->codec_name = FourCCName(entry.type);
  std::vector<Box> children = Children(reader.current(), reader.remaining());
  if (entry.type == FourCC("mp4a")) {
    std::optional<Box> esds = Find(children, FourCC("esds"));
    if (!esds) {
      if (std::optional<Box> wave = Find(children, FourCC("wave"))) {
        esds = Find(Children(wave->payload, wave->payload_size),
                    FourCC("esds"));
        if (esds) {
          ParseEsds(*esds, config);
        }
        return;
      }
    }
    if (esds) {
      ParseEsds(*esds, config);
    }
  } else if (entry.type == FourCC("ac-3")) {
    config->codec = AudioCodec::kAC3;
    config->codec_name = "ac3";
    if (std::optional<Box> dac3 = Find(children, FourCC("dac3"));
        dac3 && dac3->payload_size >= 3) {
      static constexpr int kRates[] = {48000, 44100, 32000};
      static constexpr int kChannels[] = {2, 1, 2, 3, 3, 4, 4, 5};
      const uint8_t* d = dac3->payload;
      if ((d[0] >> 6) < 3) {
        config->sample_rate = kRates[d[0] >> 6];
      }
      config->channels = kChannels[(d[1] >> 3) & 7] + ((d[1] >> 2) & 1);
    }
  } else if (entry.type == FourCC("alac")) {
    config->codec = AudioCodec::kALAC;
    config->codec_name = "alac";
    if (std::optional<Box> alac = Find(children, FourCC("alac"))) {
      config->extradata.assign(alac->start, alac->start + alac->size);
    }
  } else if (entry.type == FourCC("Opus")) {
    config->codec = AudioCodec::kOpus;
    config->codec_name = "opus";
    std::optional<Box> dops = Find(children, FourCC("dOps"));
    if (dops && dops->payload_size >= 11) {
      const uint8_t* d = dops->payload;
      config->extradata = {'O',  'p',  'u',  's',  'H',  'e',  'a',
                           'd',  1,    d[1], d[3], d[2], d[7], d[6],
                           d[5], d[4], d[9], d[8], d[10]};
      config->extradata.insert(config->extradata.end(), d + 11,
                               d + dops->payload_size);
    }
  } else if (entry.type == FourCC("fLaC")) {
    config->codec = AudioCodec::kFLAC;
    config->codec_name = "flac";
    std::optional<Box> dfla = Find(children, FourCC("dfLa"));
    constexpr size_t kStreamInfoSize = 34;
    if (dfla && dfla->payload_size >= 8 + kStreamInfoSize &&
        (dfla->payload[4] & 0x7f) == 0) {
      config->extradata.assign(dfla->payload + 8,
                               dfla->payload + 8 + kStreamInfoSize);
    }
  }
}

std::string Language(uint16_t packed) {
  std::string language;
  for (int shift = 10; shift >= 0; shift -= 5) {
    language.push_back(static_cast<char>(((packed >> shift) & 0x1f) + 0x60));
  }
  return language;
}

void ParseMetadata(const uint8_t* data,
                   size_t size,
                   MediaInfo* media_info,
                   int depth = 0) {
  constexpr int kMaxDepth = 4;
  for (const Box& box : Children(data, size)) {
    if (box.type == FourCC("meta")) {
      if (depth >= kMaxDepth) {
        continue;
      }
      Reader probe(box.payload, box.payload_size);
      probe.Skip(8);
      bool full = probe.U32() == FourCC("hdlr");
      size_t skip = full ? 4 : 0;
      if (box.payload_size > skip) {
        ParseMetadata(box.payload + skip, box.payload_size - skip, media_info,
                      depth + 1);
      }
      continue;
    }
    if (box.type != FourCC("ilst")) {
      continue;
    }
    for (const Box& item : Children(box.payload, box.payload_size)) {
      std::optional<Box> value =
          Find(Children(item.payload, item.payload_size), FourCC("data"));
      if (!value || value->payload_size < 8) {
        continue;
      }
      const uint8_t* bytes = value->payload + 8;
      size_t length = value->payload_size - 8;
      if (item.type == FourCC("covr")) {
        if (!media_info->artwork) {
          media_info->artwork =
              std::make_shared<const std::vector<uint8_t>>(bytes, bytes + length);
        }
        continue;
      }
      static const std::pair<uint32_t, const char*> kKeys[] = {
          {FourCC("\251nam"), "title"},   {FourCC("\251ART"), "artist"},
          {FourCC("\251alb"), "album"},   {FourCC("aART"), "album_artist"},
          {FourCC("\251day"), "date"},    {FourCC("\251gen"), "genre"},
          {FourCC("\251cmt"), "comment"}, {FourCC("\251too"), "encoder"},
      };
      for (const auto& [type, key] : kKeys) {
        if (item.type == type) {
          media_info->metadata.emplace_back(
              key, std::string(reinterpret_cast<const char*>(bytes), length));
        }
      }
    }
  }
}

bool ParseTrack(const uint8_t* data,
                size_t size,
                int64_t movie_timescale,
                int64_t file_size,
                size_t* sample_budget,
                MoovResult* out) {
  std::vector<Box> trak = Children(data, size);
  std::optional<Box> tkhd = Find(trak, FourCC("tkhd"));
  std::optional<Box> mdia = Find(trak, FourCC("mdia"));
  if (!tkhd || !mdia) {
    return false;
  }
  std::vector<Box> media = Children(mdia->payload, mdia->payload_size);
  std::optional<Box> mdhd = Find(media, FourCC("mdhd"));
  std::optional<Box> hdlr = Find(media, FourCC("hdlr"));
  std::optional<Box> minf = Find(media, FourCC("minf"));
  if (!mdhd || !hdlr || !minf) {
    return false;
  }
  std::optional<Box> stbl =
      Find(Children(minf->payload, minf->payload_size), FourCC("stbl"));
  if (!stbl) {
    return false;
  }

  StreamInfo info;
  Reader handler(hdlr->payload, hdlr->payload_size);
  handler.Skip(8);
  uint32_t handler_type = handler.U32();
  if (handler_type == FourCC("vide")) {
    info.type = MediaType::kVideo;
  } else if (handler_type == FourCC("soun")) {
    info.type = MediaType::kAudio;
  } else if (handler_type == FourCC("sbtl") || handler_type == FourCC("text") ||
             handler_type == FourCC("subt")) {
    info.type = MediaType::kSubtitle;
  } else {
    return false;
  }

  Reader track_header(tkhd->payload, tkhd->payload_size);
  int version = track_header.U8();
  uint32_t flags = static_cast<uint32_t>(track_header.Bits(3));
  track_header.Skip(version == 1 ? 16 : 8);
  uint32_t track_id = track_header.U32();
  track_header.Skip(version == 1 ? 12 : 8);
  track_header.Skip(16);
  int32_t matrix[4];
  for (int i = 0; i < 4; ++i) {
    matrix[i] = static_cast<int32_t>(track_header.U32());
    if (i == 1) {
      track_header.Skip(4);
    }
  }
  info.default_track = (flags & 1) != 0;
  if (std::optional<Box> udta = Find(trak, FourCC("udta"))) {
    ParseTrackUserData(udta->payload, udta->payload_size, &info);
  }

  Reader media_header(mdhd->payload, mdhd->payload_size);
  version = media_header.U8();
  media_header.Skip(3 + (version == 1 ? 16 : 8));
  const int64_t timescale = media_header.U32();
  int64_t media_duration = static_cast<int64_t>(
      version == 1 ? media_header.U64() : media_header.U32());
  uint16_t language = media_header.U16();
  if (!media_header.ok() || timescale <= 0) {
    return false;
  }
  info.language = Language(language);

  std::vector<Box> table = Children(stbl->payload, stbl->payload_size);
  std::optional<Box> stsd = Find(table, FourCC("stsd"));
  if (!stsd) {
    return false;
  }
  Reader descriptions(stsd->payload, stsd->payload_size);
  descriptions.Skip(8);
  std::vector<Box> entries =
      Children(descriptions.current(), descriptions.remaining());
  if (entries.empty()) {
    return false;
  }
  if (info.type == MediaType::kVideo) {
    ParseVideoEntry(entries[0], &info.video);
    double angle = std::atan2(static_cast<double>(matrix[1]),
                              static_cast<double>(matrix[0])) *
                   180.0 / 3.14159265358979323846;
    int degrees = static_cast<int>(std::lround(angle / 90.0)) * 90;
    info.video.rotation = ((degrees % 360) + 360) % 360;
  } else if (info.type == MediaType::kAudio) {
    ParseAudioEntry(entries[0], &info.audio);
  } else {
    const uint32_t type = entries[0].type;
    if (type == FourCC("wvtt") || type == FourCC("stpp")) {
      info.subtitle.codec_name = type == FourCC("stpp") ? "ttml" : "webvtt";
      info.subtitle.normalized = type == FourCC("stpp");
    } else if (type == FourCC("tx3g") || type == FourCC("text")) {
      info.subtitle.codec_name = "mov_text";
      if (entries[0].payload_size > 8) {
        info.subtitle.extradata.assign(
            entries[0].payload + 8,
            entries[0].payload + entries[0].payload_size);
      }
    } else {
      return false;
    }
    info.subtitle.text = true;
    if (type == FourCC("stpp")) {
      const std::string_view entry(
          reinterpret_cast<const char*>(entries[0].payload),
          entries[0].payload_size);
      info.subtitle.text = entry.find("im1i") == entry.npos &&
                           entry.find("image/png") == entry.npos;
    }
  }

  Track track;
  track.type = info.type;
  if (info.type == MediaType::kSubtitle &&
      (info.subtitle.normalized || info.subtitle.codec_name == "webvtt")) {
    track.subtitle_format = entries[0].type == FourCC("wvtt") ? "wvtt" : "stpp";
  }
  track.id = track_id;
  track.timescale = timescale;
  if (std::optional<Box> edts = Find(trak, FourCC("edts"))) {
    if (std::optional<Box> elst =
            Find(Children(edts->payload, edts->payload_size), FourCC("elst"))) {
      Reader edits(elst->payload, elst->payload_size);
      int edits_version = edits.U8();
      edits.Skip(3);
      uint32_t count = edits.U32();
      for (uint32_t i = 0; i < count && edits.ok(); ++i) {
        int64_t segment =
            static_cast<int64_t>(edits.Bits(edits_version == 1 ? 8 : 4));
        int64_t time = edits_version == 1
                           ? static_cast<int64_t>(edits.U64())
                           : static_cast<int32_t>(edits.U32());
        edits.Skip(4);
        if (!edits.ok()) {
          break;
        }
        if (time == -1) {
          track.empty =
              ClampTicks(track.empty + Rescale(segment, movie_timescale));
        } else {
          track.media_time = std::clamp<int64_t>(time, 0, kMaxTicks);
          break;
        }
      }
    }
  }

  auto entries_of = [&](uint32_t type, size_t header) -> Reader {
    std::optional<Box> box = Find(table, type);
    if (!box || box->payload_size < header) {
      return Reader(nullptr, 0);
    }
    return Reader(box->payload, box->payload_size);
  };
  std::vector<int64_t> chunk_offsets;
  if (Reader stco = entries_of(FourCC("stco"), 8); stco.remaining()) {
    stco.Skip(4);
    uint32_t count = stco.U32();
    for (uint32_t i = 0; i < count && stco.ok(); ++i) {
      chunk_offsets.push_back(stco.U32());
    }
  } else if (Reader co64 = entries_of(FourCC("co64"), 8); co64.remaining()) {
    co64.Skip(4);
    uint32_t count = co64.U32();
    for (uint32_t i = 0; i < count && co64.ok(); ++i) {
      chunk_offsets.push_back(static_cast<int64_t>(co64.U64()));
    }
  }

  size_t count = 0;
  uint32_t fixed = 0;
  int field = 32;
  Reader sizes(nullptr, 0);
  if (Reader stsz = entries_of(FourCC("stsz"), 12); stsz.remaining()) {
    stsz.Skip(4);
    fixed = stsz.U32();
    count = stsz.U32();
    if (fixed) {
      if (count > *sample_budget ||
          (file_size > 0 &&
           uint64_t{count} * fixed > static_cast<uint64_t>(file_size))) {
        LOGW("track %zu: %zu samples of %u bytes do not fit; skipped",
             out->tracks.size(), count, fixed);
        return false;
      }
    } else {
      count = std::min(count, stsz.remaining() / 4);
    }
    sizes = stsz;
  } else if (Reader stz2 = entries_of(FourCC("stz2"), 12); stz2.remaining()) {
    stz2.Skip(7);
    field = stz2.U8();
    count = stz2.U32();
    if ((field != 4 && field != 8 && field != 16) ||
        uint64_t{count} * static_cast<uint64_t>(field) >
            uint64_t{stz2.remaining()} * 8) {
      LOGW("track %zu: bad stz2 (%d-bit, %zu samples); skipped",
           out->tracks.size(), field, count);
      return false;
    }
    sizes = stz2;
  }
  if (count > *sample_budget) {
    LOGW("track %zu: too many samples (%zu); skipped", out->tracks.size(),
         count);
    return false;
  }
  *sample_budget -= count;
  track.samples.resize(count);
  for (size_t i = 0; i < count; ++i) {
    uint32_t sample_size = fixed;
    if (!fixed && field == 4) {
      sample_size = i % 2 == 0 ? *sizes.current() >> 4 : sizes.U8() & 0xf;
    } else if (!fixed) {
      sample_size = static_cast<uint32_t>(sizes.Bits(field / 8));
    }
    track.samples[i].size = std::min<uint32_t>(sample_size, INT32_MAX);
  }

  Reader stsc = entries_of(FourCC("stsc"), 8);
  stsc.Skip(4);
  uint32_t runs = stsc.U32();
  std::vector<std::pair<uint32_t, uint32_t>> chunk_runs;
  for (uint32_t i = 0; i < runs && stsc.ok(); ++i) {
    uint32_t first_chunk = stsc.U32();
    uint32_t samples_per_chunk = stsc.U32();
    stsc.Skip(4);
    if (stsc.ok() && first_chunk > 0) {
      chunk_runs.emplace_back(first_chunk - 1, samples_per_chunk);
    }
  }
  size_t sample = 0;
  for (size_t run = 0; run < chunk_runs.size() && sample < count; ++run) {
    size_t end = run + 1 < chunk_runs.size() ? chunk_runs[run + 1].first
                                             : chunk_offsets.size();
    for (size_t chunk = chunk_runs[run].first;
         chunk < end && chunk < chunk_offsets.size() && sample < count;
         ++chunk) {
      uint64_t offset = static_cast<uint64_t>(chunk_offsets[chunk]);
      for (uint32_t i = 0; i < chunk_runs[run].second && sample < count; ++i) {
        track.samples[sample].offset = offset;
        offset += track.samples[sample].size;
        ++sample;
      }
    }
  }
  if (sample < count) {
    LOGW("track %zu: the chunk table covers %zu of %zu samples",
         out->tracks.size(), sample, count);
    track.samples.resize(sample);
  }

  Reader stts = entries_of(FourCC("stts"), 8);
  stts.Skip(4);
  uint32_t deltas = stts.U32();
  int64_t dts = 0;
  sample = 0;
  uint32_t common_delta = 0;
  uint64_t common_run = 0;
  for (uint32_t i = 0; i < deltas && stts.ok() && sample < track.samples.size();
       ++i) {
    uint32_t run = stts.U32();
    uint32_t delta = stts.U32();
    if (delta > 0 && run > common_run) {
      common_run = run;
      common_delta = delta;
    }
    for (uint32_t j = 0; j < run && sample < track.samples.size(); ++j) {
      Sample& s = track.samples[sample++];
      s.dts = dts;
      s.duration = delta;
      dts += delta;
    }
  }
  for (; sample < track.samples.size(); ++sample) {
    track.samples[sample].dts = dts;
    track.samples[sample].duration = 0;
  }
  track.moov_decode_time = ClampTicks(dts);
  if (info.type == MediaType::kVideo && common_delta > 0 && common_run > 1) {
    info.video.frame_rate =
        static_cast<double>(timescale) / static_cast<double>(common_delta);
  }
  if (Reader ctts = entries_of(FourCC("ctts"), 8); ctts.remaining()) {
    ctts.Skip(4);
    uint32_t offsets = ctts.U32();
    sample = 0;
    for (uint32_t i = 0;
         i < offsets && ctts.ok() && sample < track.samples.size(); ++i) {
      uint32_t run = ctts.U32();
      auto offset = static_cast<int32_t>(ctts.U32());
      for (uint32_t j = 0; j < run && sample < track.samples.size(); ++j) {
        track.samples[sample++].pts_offset = offset;
      }
    }
  }
  for (const Sample& s : track.samples) {
    track.dts_shift =
        std::max<int64_t>(track.dts_shift, -int64_t{s.pts_offset});
  }
  if (Reader stss = entries_of(FourCC("stss"), 8); stss.remaining()) {
    track.all_sync = false;
    stss.Skip(4);
    uint32_t syncs = stss.U32();
    for (Sample& s : track.samples) {
      s.sync = false;
    }
    for (uint32_t i = 0; i < syncs && stss.ok(); ++i) {
      uint32_t number = stss.U32();
      if (number > 0 && number <= track.samples.size()) {
        track.samples[number - 1].sync = true;
      }
    }
  }
  for (Sample& s : track.samples) {
    s = MakeSample(track, s.offset, s.size, track.all_sync || s.sync, s.dts,
                   s.pts_offset, s.duration);
  }
  if (!out->fragmented && !track.all_sync && info.type == MediaType::kVideo) {
    for (size_t i = 0; i < track.samples.size(); ++i) {
      if (track.samples[i].sync) {
        track.keyframes.push_back(static_cast<uint32_t>(i));
      }
    }
  }
  if (!ParseSubsamples(stbl->payload, stbl->payload_size, &track, 0)) {
    return false;
  }
  track.moov_subsamples = track.subsamples;
  if (track.samples.empty() && !out->fragmented) {
    return false;
  }

  info.index = static_cast<int>(out->media_info.streams.size());
  info.duration = Rescale(media_duration, timescale);
  if (!track.samples.empty() && info.duration > 0) {
    uint64_t bytes = 0;
    for (const Sample& s : track.samples) {
      bytes += s.size;
    }
    info.bitrate = static_cast<int64_t>(static_cast<double>(bytes) * 8e6 /
                                        static_cast<double>(info.duration));
  }
  if (info.type == MediaType::kVideo && out->media_info.default_video_stream < 0) {
    out->media_info.default_video_stream = info.index;
  } else if (info.type == MediaType::kAudio) {
    int& chosen = out->media_info.default_audio_stream;
    if (chosen < 0) {
      chosen = info.index;
    } else {
      auto known = [](AudioCodec codec) {
        return codec != AudioCodec::kUnknown && codec != AudioCodec::kOther;
      };
      const StreamInfo& current = out->media_info.streams[chosen];
      if (known(info.audio.codec) &&
          (!known(current.audio.codec) ||
           (info.default_track && !current.default_track))) {
        chosen = info.index;
      }
    }
  } else if (info.type == MediaType::kSubtitle &&
             (info.default_track || info.forced) &&
             out->media_info.default_subtitle_stream < 0) {
    out->media_info.default_subtitle_stream = info.index;
  }
  if (info.type == MediaType::kVideo && track.nal.Initialize(info.video)) {
    track.classify = track.nal.length_size() > 0;
  }
  out->media_info.streams.push_back(std::move(info));
  out->tracks.push_back(std::move(track));
  return true;
}

}  // namespace

bool ParseMoov(const uint8_t* data,
               size_t size,
               int64_t file_size,
               MoovResult* out,
               std::string* error) {
  std::vector<Box> boxes = Children(data, size);
  std::optional<Box> mvhd = Find(boxes, FourCC("mvhd"));
  if (!mvhd) {
    *error = "no mvhd box";
    return false;
  }
  Reader header(mvhd->payload, mvhd->payload_size);
  int version = header.U8();
  header.Skip(3 + (version == 1 ? 16 : 8));
  int64_t timescale = header.U32();
  int64_t duration =
      static_cast<int64_t>(version == 1 ? header.U64() : header.U32());
  if (!header.ok() || timescale <= 0) {
    *error = "malformed mvhd box";
    return false;
  }
  out->media_info = MediaInfo();
  out->media_info.format_name = "mp4";
  out->tracks.clear();
  out->fragment_duration = kNoTimestamp;
  size_t sample_budget = kMaxSamples;
  std::optional<Box> mvex = Find(boxes, FourCC("mvex"));
  out->fragmented = mvex.has_value();
  for (const Box& box : boxes) {
    if (box.type == FourCC("trak")) {
      ParseTrack(box.payload, box.payload_size, timescale, file_size,
                 &sample_budget, out);
    } else if (box.type == FourCC("udta")) {
      ParseMetadata(box.payload, box.payload_size, &out->media_info);
    } else if (box.type == FourCC("meta")) {
      ParseMetadata(box.start, box.size, &out->media_info);
    }
  }
  if (out->tracks.empty()) {
    *error = "no supported track";
    return false;
  }
  if (out->fragmented) {
    for (const Box& box : Children(mvex->payload, mvex->payload_size)) {
      Reader reader(box.payload, box.payload_size);
      int box_version = reader.U8();
      reader.Skip(3);
      if (box.type == FourCC("mehd")) {
        auto fragment_duration = static_cast<int64_t>(
            box_version == 1 ? reader.U64() : reader.U32());
        if (reader.ok() && fragment_duration > 0) {
          out->fragment_duration = Rescale(fragment_duration, timescale);
        }
      } else if (box.type == FourCC("trex")) {
        uint32_t id = reader.U32();
        reader.Skip(4);
        uint32_t default_duration = reader.U32();
        uint32_t default_size = reader.U32();
        uint32_t default_flags = reader.U32();
        for (Track& track : out->tracks) {
          if (reader.ok() && track.id == id) {
            track.default_duration = default_duration;
            track.default_size = default_size;
            track.default_flags = default_flags;
          }
        }
      }
    }
    return true;
  }
  if (duration > 0 && duration != (version == 1 ? -1 : 0xffffffff)) {
    out->media_info.duration = Rescale(duration, timescale);
  } else {
    for (const StreamInfo& stream : out->media_info.streams) {
      out->media_info.duration =
          std::max(out->media_info.duration, stream.duration);
    }
  }
  return true;
}

}  // namespace mp4

}  // namespace lychee
